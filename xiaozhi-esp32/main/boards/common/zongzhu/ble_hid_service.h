#pragma once
// NimBLE HID-over-GATT (HOGP) Consumer Control service for Zongzhu 1.75C.
// Pairs with iPhone / Android as "1.75c" for camera shutter and media control.

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <host/ble_hs.h>
#include <host/util/util.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace zongzhu_ble {

enum ConsumerBit : uint8_t {
    kVolUp = 0x01,     // iPhone Camera Shutter & Volume +
    kVolDown = 0x02,   // Volume -
    kPlayPause = 0x04, // Play / Pause
    kNextTrack = 0x08, // Next Track
    kPrevTrack = 0x10, // Previous Track
};

class BleHidService {
public:
    static BleHidService& Instance() {
        static BleHidService inst;
        return inst;
    }

    void Start() {
        if (started_.exchange(true))
            return;
        esp_err_t ret = nimble_port_init();
        if (ret != ESP_OK) {
            ESP_LOGE(kTag, "nimble_port_init failed: %d", ret);
            return;
        }
        ble_hs_cfg.reset_cb = OnReset;
        ble_hs_cfg.sync_cb = OnSync;
        ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
        ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
        ble_hs_cfg.sm_bonding = 1;
        ble_hs_cfg.sm_mitm = 0;
        ble_hs_cfg.sm_sc = 1;
        ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
        ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

        ble_svc_gap_init();
        ble_svc_gatt_init();
        ble_svc_gap_device_name_set(kName);
        ble_svc_gap_device_appearance_set(0x03C1);

        const int rc1 = ble_gatts_count_cfg(GattSvcs());
        const int rc2 = ble_gatts_add_svcs(GattSvcs());
        if (rc1 != 0 || rc2 != 0) {
            ESP_LOGE(kTag, "GATT init failed: %d %d", rc1, rc2);
            return;
        }

        nimble_port_freertos_init(HostTask);
        ESP_LOGI(kTag, "BLE HID service started (%s)", kName);
    }

    bool IsConnected() const { return conn_handle_.load(std::memory_order_relaxed) != BLE_HS_CONN_HANDLE_NONE; }

    bool SendConsumer(uint8_t bitmask) {
        const uint16_t conn = conn_handle_.load(std::memory_order_relaxed);
        if (conn == BLE_HS_CONN_HANDLE_NONE || report_val_handle_ == 0)
            return false;

        auto send_byte = [&](uint8_t val) -> bool {
            struct os_mbuf* om = ble_hs_mbuf_from_flat(&val, 1);
            if (!om)
                return false;
            return ble_gatts_notify_custom(conn, report_val_handle_, om) == 0;
        };
        const bool ok1 = send_byte(bitmask);
        vTaskDelay(pdMS_TO_TICKS(35));
        const bool ok2 = send_byte(0x00);
        return ok1 && ok2;
    }

private:
    static constexpr const char* kTag = "BleHID";
    static constexpr char kName[] = "1.75c";
    std::atomic<bool> started_{false};
    std::atomic<uint16_t> conn_handle_{BLE_HS_CONN_HANDLE_NONE};
    uint16_t report_val_handle_ = 0;
    uint8_t own_addr_type_ = 0;
    uint8_t report_val_ = 0;
    uint8_t proto_mode_ = 1;  // Report Protocol

    static void HostTask(void*) {
        nimble_port_run();
        nimble_port_freertos_deinit();
    }

    static void OnReset(int reason) {
        ESP_LOGW(kTag, "NimBLE reset reason=%d", reason);
    }

    static void OnSync() {
        auto& self = Instance();
        if (ble_hs_id_infer_auto(0, &self.own_addr_type_) != 0) {
            ESP_LOGE(kTag, "Failed to infer BLE address type");
            return;
        }
        StartAdv();
    }

    static void StartAdv() {
        auto& self = Instance();
        struct ble_hs_adv_fields fields{};
        fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
        static const ble_uuid16_t hid_uuid = BLE_UUID16_INIT(0x1812);
        fields.uuids16 = const_cast<ble_uuid16_t*>(&hid_uuid);
        fields.num_uuids16 = 1;
        fields.uuids16_is_complete = 1;
        fields.appearance = 0x03C1;
        fields.appearance_is_present = 1;
        fields.name = reinterpret_cast<const uint8_t*>(kName);
        fields.name_len = sizeof(kName) - 1;
        fields.name_is_complete = 1;
        ble_gap_adv_set_fields(&fields);

        struct ble_gap_adv_params adv{};
        adv.conn_mode = BLE_GAP_CONN_MODE_UND;
        adv.disc_mode = BLE_GAP_DISC_MODE_GEN;
        ble_gap_adv_start(self.own_addr_type_, nullptr, BLE_HS_FOREVER, &adv, GapEvent, nullptr);
    }

    static int GapEvent(struct ble_gap_event* ev, void*) {
        auto& self = Instance();
        switch (ev->type) {
            case BLE_GAP_EVENT_CONNECT:
                if (ev->connect.status == 0) {
                    self.conn_handle_.store(ev->connect.conn_handle, std::memory_order_relaxed);
                    ble_gap_security_initiate(ev->connect.conn_handle);
                    ESP_LOGI(kTag, "BLE connected");
                } else {
                    StartAdv();
                }
                break;
            case BLE_GAP_EVENT_DISCONNECT:
                self.conn_handle_.store(BLE_HS_CONN_HANDLE_NONE, std::memory_order_relaxed);
                ESP_LOGI(kTag, "BLE disconnected");
                StartAdv();
                break;
            case BLE_GAP_EVENT_ADV_COMPLETE:
                StartAdv();
                break;
            case BLE_GAP_EVENT_ENC_CHANGE:
                ESP_LOGI(kTag, "BLE enc change status=%d", ev->enc_change.status);
                break;
            default:
                break;
        }
        return 0;
    }

    // Standard Consumer Control HID Report Descriptor (Report ID 1, 5 buttons + 3-bit padding)
    static const uint8_t* ReportMap(uint16_t& len) {
        static const uint8_t kMap[] = {
            0x05, 0x0C,       // Usage Page (Consumer)
            0x09, 0x01,       // Usage (Consumer Control)
            0xA1, 0x01,       // Collection (Application)
            0x85, 0x01,       //   Report ID (1)
            0x09, 0xE9,       //   Usage (Volume Increment)
            0x09, 0xEA,       //   Usage (Volume Decrement)
            0x09, 0xCD,       //   Usage (Play/Pause)
            0x09, 0xB5,       //   Usage (Scan Next Track)
            0x09, 0xB6,       //   Usage (Scan Previous Track)
            0x15, 0x00,       //   Logical Minimum (0)
            0x25, 0x01,       //   Logical Maximum (1)
            0x75, 0x01,       //   Report Size (1)
            0x95, 0x05,       //   Report Count (5)
            0x81, 0x02,       //   Input (Data, Var, Abs)
            0x75, 0x03,       //   Report Size (3)
            0x95, 0x01,       //   Report Count (1)
            0x81, 0x03,       //   Input (Const, Var, Abs)
            0xC0              // End Collection
        };
        len = sizeof(kMap);
        return kMap;
    }

    static int HidAccess(uint16_t, uint16_t, struct ble_gatt_access_ctxt* ctxt, void* arg) {
        auto& self = Instance();
        const uintptr_t tag = reinterpret_cast<uintptr_t>(arg);
        if (tag == 1) {  // HID Info: bcdHID=0x0111, bCountryCode=0, Flags=0x02 (Normally Connectable)
            static const uint8_t kInfo[4] = {0x11, 0x01, 0x00, 0x02};
            return os_mbuf_append(ctxt->om, kInfo, sizeof(kInfo)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        if (tag == 2) {  // Report Map
            uint16_t len = 0;
            const uint8_t* m = ReportMap(len);
            return os_mbuf_append(ctxt->om, m, len) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        if (tag == 3) {  // Protocol Mode
            if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR)
                return os_mbuf_append(ctxt->om, &self.proto_mode_, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
            if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR && OS_MBUF_PKTLEN(ctxt->om) >= 1) {
                ble_hs_mbuf_to_flat(ctxt->om, &self.proto_mode_, 1, nullptr);
                return 0;
            }
            return BLE_ATT_ERR_UNLIKELY;
        }
        if (tag == 4) {  // Input Report
            return os_mbuf_append(ctxt->om, &self.report_val_, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        if (tag == 5) {  // Report Reference Descriptor: Report ID = 1, Report Type = 1 (Input)
            static const uint8_t kRef[2] = {0x01, 0x01};
            return os_mbuf_append(ctxt->om, kRef, sizeof(kRef)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        if (tag == 6) {  // HID Control Point
            return 0;
        }
        return BLE_ATT_ERR_UNLIKELY;
    }

    static const struct ble_gatt_svc_def* GattSvcs() {
        auto& self = Instance();
        static const ble_uuid16_t kUuidHidSvc = BLE_UUID16_INIT(0x1812);
        static const ble_uuid16_t kUuidHidInfo = BLE_UUID16_INIT(0x2A4A);
        static const ble_uuid16_t kUuidReportMap = BLE_UUID16_INIT(0x2A4B);
        static const ble_uuid16_t kUuidCtrlPt = BLE_UUID16_INIT(0x2A4C);
        static const ble_uuid16_t kUuidReport = BLE_UUID16_INIT(0x2A4D);
        static const ble_uuid16_t kUuidProtoMode = BLE_UUID16_INIT(0x2A4E);
        static const ble_uuid16_t kUuidReportRef = BLE_UUID16_INIT(0x2908);

        static struct ble_gatt_dsc_def kReportDscs[] = {
            {.uuid = &kUuidReportRef.u, .att_flags = BLE_ATT_F_READ, .access_cb = HidAccess, .arg = reinterpret_cast<void*>(5)},
            {0},
        };
        static struct ble_gatt_chr_def kHidChrs[] = {
            {.uuid = &kUuidHidInfo.u, .access_cb = HidAccess, .arg = reinterpret_cast<void*>(1), .flags = BLE_GATT_CHR_F_READ},
            {.uuid = &kUuidReportMap.u, .access_cb = HidAccess, .arg = reinterpret_cast<void*>(2), .flags = BLE_GATT_CHR_F_READ},
            {.uuid = &kUuidProtoMode.u, .access_cb = HidAccess, .arg = reinterpret_cast<void*>(3), .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP},
            {.uuid = &kUuidCtrlPt.u, .access_cb = HidAccess, .arg = reinterpret_cast<void*>(6), .flags = BLE_GATT_CHR_F_WRITE_NO_RSP},
            {.uuid = &kUuidReport.u, .access_cb = HidAccess, .arg = reinterpret_cast<void*>(4), .descriptors = kReportDscs, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC, .val_handle = &self.report_val_handle_},
            {0},
        };
        static const struct ble_gatt_svc_def kSvcs[] = {
            {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &kUuidHidSvc.u, .characteristics = kHidChrs},
            {0},
        };
        return kSvcs;
    }
};

}  // namespace zongzhu_ble
