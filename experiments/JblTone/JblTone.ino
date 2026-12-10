#include <RP2040Version.h>
#if ARDUINO_PICO_MAJOR != 6 || ARDUINO_PICO_MINOR != 4 || ARDUINO_PICO_REVISION != 0
#error "Install Arduino-Pico 6.4.0 before building this sketch."
#endif

#include <BluetoothHCI.h>
#include <BluetoothLock.h>
#include <btstack.h>
#include <cstdio>
#include <cstring>
#include "Korobeiniki.h"
#include "MicLevel.h"

namespace {
constexpr uint8_t rfcommChannel = 1;
constexpr uint8_t codecs[] = {HFP_CODEC_CVSD};
// No codec negotiation: only CVSD is supported, and skipping the +BCS handshake
// avoids waiting on speakers that never answer it.
constexpr uint16_t features = 0;
constexpr uint32_t reportInterval = 1000;
constexpr uint32_t audioTimeout = 5000;
constexpr size_t maxScoSamples = 127; // One-byte payload length, two bytes per sample.
const hfp_ag_indicator_t indicators[] = {
    {1, "service", 0, 1, 1, 0, 0, 0},
    {2, "call", 0, 1, 0, 1, 1, 0},
    {3, "callsetup", 0, 3, 0, 1, 1, 0},
    {4, "battchg", 0, 5, 5, 0, 0, 0},
    {5, "signal", 0, 5, 5, 0, 1, 0},
    {6, "roam", 0, 1, 0, 0, 1, 0},
    {7, "callheld", 0, 2, 0, 1, 1, 0},
};
BluetoothHCI radio;
Korobeiniki melody(8000);
MicLevel mic;
uint8_t sdpRecord[150];
btstack_packet_callback_registration_t hciCallback;
hci_con_handle_t acl = HCI_CON_HANDLE_INVALID;
hci_con_handle_t sco = HCI_CON_HANDLE_INVALID;
uint32_t lastReport = 0;
uint32_t audioRequestedAt = 0; // 0 = no pending audio request.
bool directScoPending = false; // Our own SCO request, outside the HFP state machine.
bool hadAudio = false;
bool ready = false;

// Run on the Bluetooth stack, where the outgoing packet buffer is available.
void sendMelody() {
    const uint16_t packetSize = hci_get_sco_packet_length_for_connection(sco);
    if (packetSize < 5 || packetSize > 3 + 2 * maxScoSamples || ((packetSize - 3) & 1)) {
        return;
    }
    const size_t frames = (packetSize - 3) / 2;
    int16_t pcm[2 * maxScoSamples];
    melody.fill(pcm, frames);
    hci_reserve_packet_buffer();
    auto *packet = hci_get_outgoing_packet_buffer();
    little_endian_store_16(packet, 0, sco);
    packet[2] = packetSize - 3;
    for (size_t i = 0; i < frames; ++i) {
        little_endian_store_16(packet, 3 + 2 * i, static_cast<uint16_t>(pcm[2 * i]));
    }
    hci_send_sco_packet_buffer(packetSize);
    hci_request_sco_can_send_now_event_for_con_handle(sco);
}

void handlePacket(uint8_t type, uint16_t, uint8_t *packet, uint16_t size) {
    if (type == HCI_SCO_DATA_PACKET) {
        if (sco == HCI_CON_HANDLE_INVALID || size < 3 || READ_SCO_CONNECTION_HANDLE(packet) != sco ||
            (packet[1] & 0x30) != 0 || packet[2] != size - 3 || (packet[2] & 1)) {
            return;
        }
        for (uint16_t i = 3; i + 1 < size; i += 2) {
            mic.add(static_cast<int16_t>(little_endian_read_16(packet, i)));
        }
        return;
    }
    if (type != HCI_EVENT_PACKET || size < 3) {
        return;
    }
    const auto event = hci_event_packet_get_type(packet);
    if (event == HCI_EVENT_DISCONNECTION_COMPLETE) {
        const hci_con_handle_t handle = hci_event_disconnection_complete_get_connection_handle(packet);
        if (handle == sco) {
            sco = HCI_CON_HANDLE_INVALID; // A direct voice link has no HFP release event.
            mic = {};
        }
        if (handle == acl) {
            acl = HCI_CON_HANDLE_INVALID;
            audioRequestedAt = 0;
            directScoPending = false;
        }
        Serial.printf("Bluetooth disconnected, reason 0x%02x.\n",
                      hci_event_disconnection_complete_get_reason(packet));
        return;
    }
    if (event == HCI_EVENT_COMMAND_STATUS &&
        hci_event_command_status_get_command_opcode(packet) == hci_setup_synchronous_connection.opcode) {
        const uint8_t status = hci_event_command_status_get_status(packet);
        if (status != ERROR_CODE_SUCCESS) {
            Serial.printf("Voice link request rejected: 0x%02x.\n", status);
            directScoPending = false;
        }
        return;
    }
    if (event == HCI_EVENT_SYNCHRONOUS_CONNECTION_COMPLETE) {
        const uint8_t status = hci_event_synchronous_connection_complete_get_status(packet);
        if (status != ERROR_CODE_SUCCESS) {
            Serial.printf("Voice link attempt failed: 0x%02x.\n", status);
            directScoPending = false;
            return;
        }
        // HFP reports its own links. Adopt only the one we requested directly.
        if (directScoPending) {
            directScoPending = false;
            audioRequestedAt = 0;
            sco = hci_event_synchronous_connection_complete_get_handle(packet);
            melody.reset();
            mic = {};
            lastReport = millis();
            hci_request_sco_can_send_now_event_for_con_handle(sco);
        }
        return;
    }
    if (event == HCI_EVENT_SCO_CAN_SEND_NOW && sco != HCI_CON_HANDLE_INVALID) {
        if (hci_event_sco_can_send_now_get_handle(packet) == sco) {
            sendMelody();
        }
        return;
    }
    if (event != HCI_EVENT_HFP_META) {
        return;
    }

    switch (hci_event_hfp_meta_get_subevent_code(packet)) {
    case HFP_SUBEVENT_SERVICE_LEVEL_CONNECTION_ESTABLISHED: {
        const uint8_t status = hfp_subevent_service_level_connection_established_get_status(packet);
        if (status != ERROR_CODE_SUCCESS) {
            Serial.printf("HFP connection failed: 0x%02x.\n", status);
            break;
        }
        acl = hfp_subevent_service_level_connection_established_get_acl_handle(packet);
        Serial.println("HFP connected. Opening hands-free audio...");
        const uint8_t result = hfp_ag_establish_audio_connection(acl);
        if (result != ERROR_CODE_SUCCESS) {
            Serial.printf("Could not request hands-free audio: 0x%02x.\n", result);
        } else {
            audioRequestedAt = millis() | 1;
        }
        break;
    }
    case HFP_SUBEVENT_AUDIO_CONNECTION_ESTABLISHED: {
        audioRequestedAt = 0;
        const uint8_t status = hfp_subevent_audio_connection_established_get_status(packet);
        if (status != ERROR_CODE_SUCCESS) {
            Serial.printf("Hands-free audio failed: 0x%02x.\n", status);
            break;
        }
        const uint8_t codec = hfp_subevent_audio_connection_established_get_negotiated_codec(packet);
        if (codec != HFP_CODEC_CVSD) {
            Serial.printf("Unsupported hands-free codec: 0x%02x.\n", codec);
            hfp_ag_release_audio_connection(acl);
            break;
        }
        sco = hfp_subevent_audio_connection_established_get_sco_handle(packet);
        melody.reset();
        mic = {};
        lastReport = millis();
        hci_request_sco_can_send_now_event_for_con_handle(sco);
        break;
    }
    case HFP_SUBEVENT_SERVICE_LEVEL_CONNECTION_RELEASED:
        acl = HCI_CON_HANDLE_INVALID;
        audioRequestedAt = 0;
        // Fall through: a released service cannot carry audio.
    case HFP_SUBEVENT_AUDIO_CONNECTION_RELEASED:
        sco = HCI_CON_HANDLE_INVALID;
        mic = {};
        break;
    default:
        break;
    }
}

void pairSpeaker() {
    {
        BluetoothLock lock;
        if (sco != HCI_CON_HANDLE_INVALID) {
            melody.reset();
            return;
        }
        if (acl != HCI_CON_HANDLE_INVALID) {
            const uint8_t status = hfp_ag_establish_audio_connection(acl);
            if (status != ERROR_CODE_SUCCESS) {
                Serial.printf("Could not retry hands-free audio: 0x%02x.\n", status);
            } else {
                Serial.println("Retrying hands-free audio...");
                audioRequestedAt = millis() | 1;
            }
            return;
        }
    }
    Serial.println("Scanning for JBL Charge 2+ ...");
    auto devices = radio.scan(BluetoothHCI::any_cod, 8);
    for (auto &device : devices) {
        const char *name = device.name();
        if (std::strcmp(name, "JBL Charge 2+") == 0 ||
            std::strcmp(name, "JBL Charge 2 Plus") == 0) {
#ifdef JBL_TONE_ALLOW_LEGACY_KEY
            Serial.println("Legacy test: encrypted Bluetooth keys of at least 7 bytes allowed.");
#endif
            Serial.printf("Connecting hands-free to %s (%s)\n", name, device.addressString());
            bd_addr_t address;
            std::memcpy(address, device.address(), sizeof(address));
            BluetoothLock lock;
            const uint8_t status = hfp_ag_establish_service_level_connection(address);
            if (status != ERROR_CODE_SUCCESS) {
                Serial.printf("Could not request HFP connection: 0x%02x.\n", status);
            }
            return;
        }
    }
    Serial.println("JBL Charge 2+ not found. Disconnect other sources and try again in pairing mode.");
}

void reportAudio() {
    MicLevel interval;
    bool report = false;
    bool audio = false;
    bool timedOut = false;
    bool staleDirect = false;
    bool triedDirect = false;
    uint8_t directStatus = ERROR_CODE_SUCCESS;
    char diag[120] = "";
    {
        BluetoothLock lock;
        audio = sco != HCI_CON_HANDLE_INVALID;
        const uint32_t now = millis();
        if (audioRequestedAt && now - audioRequestedAt >= audioTimeout) {
            audioRequestedAt = 0;
            timedOut = true;
            staleDirect = directScoPending;
            directScoPending = false;
            hfp_connection_t *hfp = acl == HCI_CON_HANDLE_INVALID
                ? nullptr : get_hfp_connection_context_for_acl_handle(acl, HFP_ROLE_AG);
            if (hfp) {
                snprintf(diag, sizeof(diag),
                         "HFP diag: state=%u codecs=%u pending=%u scoSetup=%u hciReady=%u rfcommReady=%u",
                         hfp->state, hfp->codecs_state, hfp->establish_audio_connection,
                         hfp_sco_setup_active(), hci_can_send_command_packet_now(),
                         rfcomm_can_send_packet_now(hfp->rfcomm_cid));
            }
            // The HFP stack never sent its request. Ask the controller for a plain
            // CVSD SCO link (HV1-HV3, no EDR) on the established connection instead.
            if (!staleDirect && !audio && acl != HCI_CON_HANDLE_INVALID && !hfp_sco_setup_active()) {
                triedDirect = true;
                directStatus = hci_send_cmd(&hci_setup_synchronous_connection, acl, 8000, 8000, 0xFFFF,
                                            hci_get_sco_voice_setting(), 0xFF, 0x03C7);
                if (directStatus == ERROR_CODE_SUCCESS) {
                    directScoPending = true;
                    audioRequestedAt = now | 1;
                }
            }
        }
        if (audio && now - lastReport >= reportInterval) {
            lastReport = now;
            interval = mic;
            mic = {};
            report = true;
        }
    }
    if (timedOut) {
        if (diag[0]) {
            Serial.println(diag);
        }
        if (staleDirect) {
            Serial.println("Direct voice link got no answer within 5 s. Tap BOOTSEL or send p to retry.");
        } else if (triedDirect && directStatus == ERROR_CODE_SUCCESS) {
            Serial.println("Hands-free audio did not open. Requesting the voice link directly...");
        } else if (triedDirect) {
            Serial.printf("Direct voice link request failed: 0x%02x. Tap BOOTSEL or send p to retry.\n",
                          directStatus);
        } else {
            Serial.println("Hands-free audio did not open within 5 s. Tap BOOTSEL or send p to retry.");
        }
    }
    if (audio != hadAudio) {
        hadAudio = audio;
        digitalWrite(LED_BUILTIN, audio ? HIGH : LOW);
        Serial.println(audio ? "Hands-free audio active: Tetris + JBL mic."
                             : "Hands-free audio disconnected. Press BOOTSEL or send p to retry.");
    }
    if (report) {
        if (interval.samples()) {
            Serial.printf("JBL mic: %.1f dBFS RMS (%lu samples)\n", interval.dbfs(),
                          static_cast<unsigned long>(interval.samples()));
        } else {
            Serial.println("JBL mic: no valid audio samples this second");
        }
    }
}
} // namespace

void setup() {
    Serial.begin(115200);
    pinMode(LED_BUILTIN, OUTPUT);
    l2cap_init();
#ifdef ENABLE_BLE
    sm_init();
#endif
    rfcomm_init();
    sdp_init();
    // Match the working stereo build: answer pairing prompts and let the speaker keep its role.
    hci_set_master_slave_policy(0);
    gap_set_local_name("Pico JBL 00:00:00:00:00:00");
    gap_ssp_set_auto_accept(true);
    gap_discoverable_control(1);
    gap_set_class_of_device(0x40020C); // Telephony service, smartphone: what a hands-free speaker expects.
    hci_set_sco_voice_setting(0x60); // Controller delivers 16-bit PCM for CVSD.
    hfp_ag_init(rfcommChannel);
    hfp_ag_init_supported_features(features);
    hfp_ag_init_codecs(sizeof(codecs), codecs);
    hfp_ag_init_ag_indicators(sizeof(indicators) / sizeof(indicators[0]), indicators);
    hfp_ag_create_sdp_record_with_codecs(sdpRecord, sdp_create_service_record_handle(),
                                        rfcommChannel, "Pico JBL Hands-Free", 0, features,
                                        sizeof(codecs), codecs);
    if (sdp_register_service(sdpRecord) != ERROR_CODE_SUCCESS) {
        Serial.println("Could not register the hands-free service.");
        return;
    }
    hciCallback.callback = handlePacket;
    hci_add_event_handler(&hciCallback);
    hci_register_sco_packet_handler(handlePacket);
    hfp_ag_register_packet_handler(handlePacket);
    radio.install();
#ifdef JBL_TONE_ALLOW_LEGACY_KEY
    gap_set_required_encryption_key_size(7);
#endif
    radio.begin();
    ready = true;
    Serial.println("JBL hands-free ready: BOOTSEL/p pair, t restart Tetris.");
}

void loop() {
    if (!ready) {
        delay(100);
        return;
    }

    reportAudio();
    const int command = Serial.read();
    if (BOOTSEL) {
        while (BOOTSEL) {
            delay(5);
        }
        pairSpeaker();
    } else if (command == 'p' || command == 'P') {
        pairSpeaker();
    } else if (command == 't' || command == 'T') {
        BluetoothLock lock;
        melody.reset();
    }
    delay(1);
}
