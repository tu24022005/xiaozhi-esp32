#pragma once

// Andy Smart Home: low-voltage demonstration only. Hardware relay polarity
// MUST be confirmed by the owner; GPIOs remain inputs until web arming.
#include "mcp_server.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <driver/gpio.h>
#include <driver/ledc.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_err.h>
#include <esp_random.h>
#include <esp_timer.h>

class SmartHomeController {
    static constexpr const char* TAG = "AndyHome";
    static constexpr std::array<gpio_num_t, 3> pins_{GPIO_NUM_8, GPIO_NUM_9, GPIO_NUM_10};
    static constexpr std::array<const char*, 3> names_{"fan1", "fan2", "pump"};
    static constexpr int64_t pump_limit_us_ = 30LL * 1000 * 1000;

    // Unused by this board's display, audio and other smart-home GPIOs.
    static constexpr gpio_num_t door_pin_ = GPIO_NUM_12;
    static constexpr ledc_mode_t door_mode_ = LEDC_LOW_SPEED_MODE;
    static constexpr ledc_channel_t door_channel_ = LEDC_CHANNEL_7;
    static constexpr ledc_timer_t door_timer_ = LEDC_TIMER_3;
    static constexpr int64_t door_limit_us_ = 1200000;
    static constexpr uint32_t door_closed_us_ = 1000;
    static constexpr uint32_t door_open_us_ = 1500;
    bool door_pin_ok_ = false, door_pwm_ready_ = false, door_fault_ = false, door_armed_ = false;
    int door_target_ = -1;
    int64_t door_deadline_ = 0;

    std::mutex mutex_;
    std::array<bool, 3> on_{};
    bool armed_ = false;
    bool network_available_ = false;
    bool active_low_ = true;
    bool relay_pins_ok_ = false;
    bool flame_ok_ = false;
    adc_oneshot_unit_handle_t adc_ = nullptr;
    esp_timer_handle_t pump_timer_ = nullptr;
    bool timer_ok_ = false;
    int64_t pump_deadline_ = 0;
    httpd_handle_t server_ = nullptr;
    std::string web_key_;

    static const char* Bool(bool b) { return b ? "true" : "false"; }

    static int Index(std::string_view name) {
        for (size_t i = 0; i < names_.size(); ++i) {
            if (name == names_[i]) return static_cast<int>(i);
        }
        return -1;
    }

    int Level(bool on) const {
        return (on != active_low_) ? 1 : 0;
    }

    bool DriveLocked(int i, bool on) {
        if (gpio_set_level(pins_[i], Level(on)) != ESP_OK) return false;
        if (i == 2) {
            if (on && !on_[i]) pump_deadline_ = esp_timer_get_time() + pump_limit_us_;
            if (!on) pump_deadline_ = 0;
        }
        on_[i] = on;
        return true;
    }

    bool AllOffLocked() {
        if (!armed_) return false;
        bool ok = true;
        for (int i = 0; i < 3; ++i) {
            if (!DriveLocked(i, false)) ok = false;
        }
        return ok;
    }

    // This channel is owned exclusively by SmartHomeController. The mutex
    // serializes all writes from MCP, HTTP and esp_timer, so no fade service is needed.
    esp_err_t WriteDoorDutyLocked(uint32_t duty) {
        esp_err_t err = ledc_set_duty(door_mode_, door_channel_, duty);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Door ledc_set_duty(%lu): %s", static_cast<unsigned long>(duty), esp_err_to_name(err));
            return err;
        }
        err = ledc_update_duty(door_mode_, door_channel_);
        if (err != ESP_OK)
            ESP_LOGE(TAG, "Door ledc_update_duty: %s", esp_err_to_name(err));
        return err;
    }

    // Called with mutex_ held; stopping PWM does not confirm the physical position.
    bool StopDoorLocked(bool disarm) {
        if (disarm) door_armed_ = false;
        if (door_deadline_ == 0) return !door_fault_;
        if (disarm) door_target_ = -1;
        bool ok = WriteDoorDutyLocked(0) == ESP_OK;
        if (!ok) {
            ledc_stop(door_mode_, door_channel_, 0);
            door_fault_ = true;
            door_armed_ = false;
            door_target_ = -1;
            ESP_LOGE(TAG, "Door PWM stop failed; servo disabled until reboot");
        }
        door_deadline_ = 0;
        return ok;
    }

    bool ArmDoor() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (door_armed_ || door_fault_ || !door_pin_ok_ || !timer_ok_ || !network_available_) return false;
        if (!door_pwm_ready_) {
            ledc_timer_config_t t{};
            t.speed_mode = door_mode_;
            t.duty_resolution = LEDC_TIMER_14_BIT;
            t.timer_num = door_timer_;
            t.freq_hz = 50;
            t.clk_cfg = LEDC_AUTO_CLK;
            esp_err_t err = ledc_timer_config(&t);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Door ledc_timer_config: %s", esp_err_to_name(err));
                return false;
            }
            ledc_channel_config_t c{};
            c.gpio_num = door_pin_;
            c.speed_mode = door_mode_;
            c.channel = door_channel_;
            c.intr_type = LEDC_INTR_DISABLE;
            c.timer_sel = door_timer_;
            c.duty = 0;
            c.hpoint = 0;
            err = ledc_channel_config(&c);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Door ledc_channel_config: %s", esp_err_to_name(err));
                door_fault_ = true;
                return false;
            }
            door_pwm_ready_ = true;
            if (WriteDoorDutyLocked(0) != ESP_OK) {
                ledc_stop(door_mode_, door_channel_, 0);
                door_fault_ = true;
                return false;
            }
            ESP_LOGI(TAG, "Door PWM v2 initialized, GPIO12 @ %lu Hz",
                     static_cast<unsigned long>(ledc_get_freq(door_mode_, door_timer_)));
        }
        door_target_ = -1;
        door_armed_ = true;
        ESP_LOGI(TAG, "Door control armed; no motion commanded");
        return true;
    }

    ToolResult SetDoor(bool open) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!door_armed_ || door_fault_ || !network_available_ || !timer_ok_)
            return std::unexpected(std::string("Servo chưa sẵn sàng. Cấp quyền servo trên Web sau khi kiểm tra cơ khí và nguồn."));
        if (door_deadline_ != 0)
            return std::unexpected(std::string("Servo đang nhận xung; hãy đợi rồi thử lại."));
        const uint32_t pulse = open ? door_open_us_ : door_closed_us_;
        const uint32_t duty = (pulse * (1UL << 14) + 10000) / 20000;
        if (WriteDoorDutyLocked(duty) != ESP_OK) {
            ledc_stop(door_mode_, door_channel_, 0);
            door_fault_ = true;
            door_armed_ = false;
            door_target_ = -1;
            return std::unexpected(std::string("Lỗi PWM servo; đã khóa điều khiển đến khi khởi động lại."));
        }
        door_target_ = open ? 1 : 0;
        door_deadline_ = esp_timer_get_time() + door_limit_us_;
        ESP_LOGI(TAG, "Door target: %s", open ? "OPEN" : "CLOSED");
        return ReturnValue{std::string(open ? "Đã gửi lệnh MỞ cửa mô hình" : "Đã gửi lệnh ĐÓNG cửa mô hình") +
            "; chưa xác nhận vị trí thực. PWM tự ngắt sau khoảng 1,2 giây."};
    }

    void CheckPumpTimeout() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (armed_ && on_[2] && pump_deadline_ != 0 &&
            esp_timer_get_time() >= pump_deadline_) {
            if (DriveLocked(2, false)) ESP_LOGI(TAG, "Pump timeout: output OFF");
            else ESP_LOGE(TAG, "Pump timeout: GPIO write failed");
        }
        if (door_deadline_ != 0 && esp_timer_get_time() >= door_deadline_) {
            if (StopDoorLocked(false)) ESP_LOGI(TAG, "Door PWM released");
        }
    }

    // Only local, authenticated web setup can arm relay outputs.
    bool Arm(bool low) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (armed_ || !relay_pins_ok_ || !network_available_) return false;
        active_low_ = low;
        for (auto pin : pins_) {
            // Preload inactive output latch before switching direction.
            if (gpio_set_level(pin, Level(false)) != ESP_OK ||
                gpio_set_direction(pin, GPIO_MODE_OUTPUT) != ESP_OK) {
                for (auto p : pins_) {
                    gpio_set_level(p, Level(false));
                    gpio_set_direction(p, GPIO_MODE_INPUT);
                }
                return false;
            }
        }
        on_.fill(false);
        armed_ = true;
        return true;
    }

    ToolResult SetDevice(std::string_view name, bool on) {
        const int i = Index(name);
        if (i < 0) return std::unexpected(std::string("Thiết bị không hợp lệ."));
        std::lock_guard<std::mutex> lock(mutex_);
        if (!armed_) return std::unexpected(std::string(
            "Relay chưa được bật quyền điều khiển. Hãy xác nhận mức kích trên Web."));
        if (on && !network_available_) return std::unexpected(std::string("Mạng đang ngắt; không bật tải."));
        if (i == 2 && on && !timer_ok_) return std::unexpected(std::string(
            "Không thể bật bơm: bộ định thời an toàn chưa hoạt động."));
        if (!DriveLocked(i, on)) return std::unexpected(std::string("Lỗi xuất tín hiệu GPIO."));
        return ReturnValue{std::string(name) + (on ? ": đã gửi tín hiệu BẬT" : ": đã gửi tín hiệu TẮT") +
            "; chưa có phản hồi vật lý." + ((i == 2 && on) ? " Bơm được đặt tự tắt sau khoảng 30 giây." : "")};
    }

    ToolResult AllOff() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!AllOffLocked()) return std::unexpected(std::string("Relay chưa sẵn sàng hoặc ghi GPIO thất bại."));
        return ReturnValue{std::string("Đã gửi tín hiệu TẮT cho ba relay; chưa có phản hồi vật lý.")};
    }

    std::string Status() {
        std::lock_guard<std::mutex> lock(mutex_);
        int gas = -1;
        if (adc_) {
            int v = 0;
            if (adc_oneshot_read(adc_, ADC_CHANNEL_0, &v) == ESP_OK) gas = v;
        }
        const int flame = flame_ok_ ? gpio_get_level(GPIO_NUM_2) : -1;
        char out[560];
        snprintf(out, sizeof(out),
                 "{\"armed\":%s,\"relay_active_low\":%s,\"fan1\":%s,\"fan2\":%s,"
                 "\"pump\":%s,\"gas_raw\":%d,\"flame_do\":%d,\"pump_timer_ok\":%s,"
                 "\"sensor_calibrated\":false,\"physical_feedback\":false,"
                 "\"door_armed\":%s,\"door_target\":\"%s\",\"door_pulsing\":%s,\"door_fault\":%s}",
                 Bool(armed_), Bool(active_low_), Bool(on_[0]), Bool(on_[1]),
                 Bool(on_[2]), gas, flame, Bool(timer_ok_), Bool(door_armed_),
                 door_target_ < 0 ? "unknown" : door_target_ == 1 ? "open" : "closed",
                 Bool(door_deadline_ != 0), Bool(door_fault_));
        return out;
    }

    void RegisterTools() {
        auto& mcp = McpServer::GetInstance();
        PropertyList args;
        args.AddProperty(Property("device", kPropertyTypeString));
        args.AddProperty(Property("on", kPropertyTypeBoolean));
        mcp.AddTool("self.smarthome.set_device",
            "Điều khiển một tải DC mô hình. Bắt buộc có yêu cầu rõ ràng của người dùng; "
            "device chỉ nhận fan1 (quạt 1), fan2 (quạt 2), pump (máy bơm). "
            "on=true bật, on=false tắt. Bơm giới hạn 30 giây. "
            "Không tự bật tải khi có tín hiệu gas/lửa. Chỉ xác nhận tín hiệu GPIO, không khẳng định tải đã hoạt động.",
            args, [this](const PropertyList& p) -> ToolResult {
                return SetDevice(p["device"].value<std::string>(), p["on"].value<bool>());
            });
        mcp.AddTool("self.smarthome.all_off",
            "Tắt cả hai quạt và máy bơm khi người dùng yêu cầu.",
            PropertyList(), [this](const PropertyList&) -> ToolResult { return AllOff(); });
        PropertyList door_args;
        door_args.AddProperty(Property("open", kPropertyTypeBoolean));
        mcp.AddTool("self.smarthome.set_door",
            "Mở hoặc đóng cửa mô hình bằng servo SG90, chỉ khi người dùng yêu cầu rõ ràng. "
            "open=true là mở cửa, open=false là đóng cửa. Không tự mở, không tự đóng khi có gas/lửa. "
            "Chỉ xác nhận lệnh đã gửi, không có phản hồi vị trí. Không dùng cho cửa thật hoặc khóa an ninh.",
            door_args, [this](const PropertyList& p) -> ToolResult {
                return SetDoor(p["open"].value<bool>());
            });
        mcp.AddTool("self.smarthome.status",
            "Đọc trạng thái lệnh relay, door_target (lệnh cuối cho servo, không phải vị trí thực), ADC thô MQ-2 (gas_raw 0..4095), mức DO cảm biến lửa "
            "(flame_do 0/1); -1 là lỗi đọc. MQ-2 chưa hiệu chuẩn, DO chưa xác định cực tính. "
            "Không suy ra ppm, có/không có gas/lửa hoặc an toàn môi trường chỉ từ các giá trị này.",
            PropertyList(), [this](const PropertyList&) -> ToolResult {
                return ReturnValue{Status()};
            });
    }

    static SmartHomeController& Self(httpd_req_t* r) {
        return *static_cast<SmartHomeController*>(r->user_ctx);
    }

    static esp_err_t Reply(httpd_req_t* r, const char* status, const char* type, const std::string& body) {
        httpd_resp_set_status(r, status);
        httpd_resp_set_type(r, type);
        httpd_resp_set_hdr(r, "Cache-Control", "no-store");
        httpd_resp_set_hdr(r, "X-Content-Type-Options", "nosniff");
        httpd_resp_set_hdr(r, "X-Frame-Options", "DENY");
        return httpd_resp_send(r, body.data(), body.size());
    }

    bool Authorized(httpd_req_t* r) const {
        char key[33]{};
        if (web_key_.size() != 32 ||
            httpd_req_get_hdr_value_str(r, "X-Andy-Key", key, sizeof(key)) != ESP_OK ||
            strlen(key) != web_key_.size()) return false;
        unsigned diff = 0;
        for (size_t i = 0; i < web_key_.size(); ++i) diff |= static_cast<unsigned>(key[i] ^ web_key_[i]);
        return diff == 0;
    }

    static esp_err_t Unauthorized(httpd_req_t* r) {
        return Reply(r, "401 Unauthorized", "text/plain; charset=utf-8", "Nhập mã truy cập từ Serial Monitor.");
    }

    static esp_err_t Root(httpd_req_t* r) {
        httpd_resp_set_hdr(r, "Content-Security-Policy",
            "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'");
        return Reply(r, "200 OK", "text/html; charset=utf-8", kPage);
    }

    static esp_err_t GetStatus(httpd_req_t* r) {
        auto& self = Self(r);
        if (!self.Authorized(r)) return Unauthorized(r);
        return Reply(r, "200 OK", "application/json", self.Status());
    }

    static esp_err_t Command(httpd_req_t* r) {
        auto& self = Self(r);
        if (!self.Authorized(r)) return Unauthorized(r);
        if (r->content_len != 0)
            return Reply(r, "400 Bad Request", "text/plain", "Expected empty POST body.");
        char query[120]{}, op[24]{}, device[16]{}, state[12]{};
        if (httpd_req_get_url_query_str(r, query, sizeof(query)) != ESP_OK ||
            httpd_query_key_value(query, "op", op, sizeof(op)) != ESP_OK) {
            return Reply(r, "400 Bad Request", "text/plain", "Missing or invalid command.");
        }
        std::string_view action(op);
        if (action == "arm") {
            if (httpd_query_key_value(query, "state", state, sizeof(state)) != ESP_OK ||
                (strcmp(state, "low") != 0 && strcmp(state, "high") != 0))
                return Reply(r, "400 Bad Request", "text/plain", "Choose low or high.");
            return self.Arm(strcmp(state, "low") == 0)
                ? Reply(r, "200 OK", "application/json", self.Status())
                : Reply(r, "409 Conflict", "text/plain; charset=utf-8", "Không thể cấp quyền hoặc đã cấp quyền. Khởi động lại để đổi mức kích.");
        }
        if (action == "door_arm") {
            if (!self.ArmDoor()) return Reply(r, "409 Conflict", "text/plain; charset=utf-8",
                "Không thể cấp quyền servo. Kiểm tra nguồn, mạng và trạng thái.");
        } else if (action == "door_disable") {
            bool ok;
            {
                std::lock_guard<std::mutex> lock(self.mutex_);
                ok = self.StopDoorLocked(true);
            }
            if (!ok) return Reply(r, "409 Conflict", "text/plain; charset=utf-8",
                "Lỗi ngắt PWM. Ngắt nguồn servo và khởi động lại.");
        } else if (action == "door") {
            if (httpd_query_key_value(query, "state", state, sizeof(state)) != ESP_OK ||
                (strcmp(state, "open") != 0 && strcmp(state, "closed") != 0))
                return Reply(r, "400 Bad Request", "text/plain", "Invalid door position.");
            auto result = self.SetDoor(strcmp(state, "open") == 0);
            if (!result) return Reply(r, "409 Conflict", "text/plain; charset=utf-8", result.error());
        } else if (action == "off") {
            auto result = self.AllOff();
            if (!result) return Reply(r, "409 Conflict", "text/plain; charset=utf-8", result.error());
        } else if (action == "set") {
            if (httpd_query_key_value(query, "device", device, sizeof(device)) != ESP_OK ||
                httpd_query_key_value(query, "state", state, sizeof(state)) != ESP_OK ||
                (strcmp(state, "on") != 0 && strcmp(state, "off") != 0))
                return Reply(r, "400 Bad Request", "text/plain", "Invalid device or state.");
            auto result = self.SetDevice(device, strcmp(state, "on") == 0);
            if (!result) return Reply(r, "409 Conflict", "text/plain; charset=utf-8", result.error());
        } else {
            return Reply(r, "400 Bad Request", "text/plain", "Unknown command.");
        }
        return Reply(r, "200 OK", "application/json", self.Status());
    }

    static constexpr const char* kPage = R"HTML(<!doctype html>
<html lang="vi"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Andy Smart Home</title><style>
:root{color-scheme:light dark;font:16px system-ui,sans-serif;--bg:#091a20;--surface:#142c34;--ink:#eefbf7;--muted:#a4c0c1;--green:#60e4ae}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink)}main{max-width:720px;padding:25px 18px 44px;margin:auto}h1{font-size:32px;margin:0 0 5px}h2{font-size:18px;margin:0 0 12px}p{margin:8px 0;color:var(--muted);line-height:1.5}section{background:var(--surface);padding:17px;border-radius:15px;margin-top:14px;border:1px solid #28434c}.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));gap:12px}.grid section{margin-top:0}label{display:block}input,select,button{font:inherit;border-radius:10px;padding:10px 12px;border:1px solid #4c6970;color:var(--ink);background:#10242b}input[type=password]{width:100%;margin:8px 0}input[type=checkbox]{width:auto}button{cursor:pointer;background:#257757;font-weight:650}button:disabled{opacity:.4;cursor:not-allowed}.danger{background:#873b41}.state{font-size:23px;color:var(--green);font-weight:700;margin:8px 0 15px}.actions{display:flex;gap:8px;flex-wrap:wrap}.muted{font-size:13px;color:var(--muted)}#message{min-height:24px;color:#f4ca88}#access{color:var(--muted)}.off{color:#a4c0c1}
</style></head><body><main>
<h1>Andy Smart Home</h1><p>ESP32-S3 · Điều khiển nội bộ · SG90 PWM v2</p>
<section><h2>Kết nối</h2><label for="key">Mã truy cập (Serial Monitor)</label>
<input type="password" id="key" autocomplete="off" maxlength="32" placeholder="32 ký tự HEX"><button id="connect">Kết nối</button>
<p id="access">Chưa xác thực</p><p class="muted">Chỉ dùng trên Wi-Fi tin cậy. Không chuyển tiếp cổng ra Internet.</p></section>
<section id="setup"><h2>Thiết lập relay</h2>
<p>Ngắt nguồn tải trước khi xác nhận mức kích; relay cần điện trở kéo về mức TẮT đúng cực tính khi ESP32 reset.</p>
<label for="polarity">Mức tín hiệu khi bật relay</label><select id="polarity"><option value="">Chọn sau khi kiểm tra</option><option value="low">LOW bật</option><option value="high">HIGH bật</option></select>
<p><label><input type="checkbox" id="verified"> Đã kiểm tra tương thích 3,3V, mức kích và đã ngắt các tải.</label></p>
<button id="arm" disabled>Cấp quyền điều khiển</button><p id="relaystate">Relay chưa cấp quyền.</p></section>
<section><h2>Thiết bị</h2><div class="grid">
<section><h2>Quạt 1</h2><div class="state" id="fan1">—</div><div class="actions"><button data-dev="fan1" data-state="on" disabled>Bật</button><button data-dev="fan1" data-state="off" disabled>Tắt</button></div></section>
<section><h2>Quạt 2</h2><div class="state" id="fan2">—</div><div class="actions"><button data-dev="fan2" data-state="on" disabled>Bật</button><button data-dev="fan2" data-state="off" disabled>Tắt</button></div></section>
<section><h2>Máy bơm</h2><div class="state" id="pump">—</div><div class="actions"><button data-dev="pump" data-state="on" disabled>Bật</button><button data-dev="pump" data-state="off" disabled>Tắt</button></div><p class="muted">Tự tắt sau khoảng 30 giây.</p></section>
</div><p class="muted">Trạng thái lệnh GPIO, không phải phản hồi vật lý.</p><button id="off" class="danger" disabled>Tắt tất cả tải</button></section>
<section><h2>Cửa mô hình · SG90</h2>
<p class="muted">GPIO12. Dùng nguồn servo riêng, GND chung. Kiểm tra servo không gắn cửa trước. PWM chỉ phát khoảng 1,2 giây, không giữ lực và không xác nhận vị trí.</p>
<p><label><input type="checkbox" id="doorverified"> Đã kiểm tra nguồn, dây và hành trình cơ khí an toàn.</label></p>
<div class="actions"><button id="doorarm" disabled>Cấp quyền servo</button><button id="doordisable" class="danger" disabled>Ngắt quyền servo</button></div>
<p id="dooraccess">Servo chưa cấp quyền.</p><div class="state" id="doorstate">—</div>
<div class="actions"><button id="dooropen" disabled>Mở cửa</button><button id="doorclose" disabled>Đóng cửa</button></div></section>
<section><h2>Cảm biến</h2><div class="grid">
<div><p>MQ-2 · ADC thô</p><div class="state" id="gas">—</div></div>
<div><p>Cảm biến lửa · mức DO</p><div class="state" id="flame">—</div></div></div>
<p class="muted">Chưa hiệu chuẩn; không kết luận nồng độ gas, phát hiện lửa hay an toàn. Đây là mô hình học tập, không thay cho hệ báo cháy/báo gas đạt chuẩn.</p></section>
<p role="status" id="message"></p></main>
<script>
const el=id=>document.getElementById(id);let key='',connected=false,armed=false,busy=false,doorArmed=false,doorPulsing=false,doorFault=false;
function controls(){el('arm').disabled=busy||!connected||armed||!el('verified').checked||!el('polarity').value;
el('off').disabled=busy||!connected||!armed;document.querySelectorAll('[data-dev]').forEach(b=>b.disabled=busy||!connected||!armed);
el('doorarm').disabled=busy||!connected||doorArmed||doorFault||!el('doorverified').checked;
el('doordisable').disabled=busy||!connected||!doorArmed;
el('dooropen').disabled=el('doorclose').disabled=busy||!connected||!doorArmed||doorPulsing||doorFault;}
async function request(path,method='GET'){const r=await fetch(path,{method,headers:{'X-Andy-Key':key},cache:'no-store'});if(!r.ok)throw Error(await r.text());return r.json();}
function show(s){connected=true;armed=s.armed;doorArmed=s.door_armed;doorPulsing=s.door_pulsing;doorFault=s.door_fault;el('access').textContent='Đã kết nối';el('relaystate').textContent=armed?'Đã cấp quyền · '+(s.relay_active_low?'LOW bật':'HIGH bật'):'Relay chưa cấp quyền.';
for(const n of ['fan1','fan2','pump']){el(n).textContent=!armed?'Chưa cấp quyền':s[n]?'BẬT':'TẮT';el(n).classList.toggle('off',!s[n]);}
el('dooraccess').textContent=doorFault?'Lỗi servo · kiểm tra nguồn và reset':doorArmed?'Đã cấp quyền servo':'Servo chưa cấp quyền.';
el('doorstate').textContent=(s.door_target==='open'?'Lệnh cuối: MỞ':s.door_target==='closed'?'Lệnh cuối: ĐÓNG':'Chưa có lệnh')+(doorPulsing?' · đang phát PWM':'');
el('gas').textContent=s.gas_raw<0?'Chưa đọc':s.gas_raw+' / 4095';el('flame').textContent=s.flame_do<0?'Chưa đọc':s.flame_do?'HIGH (1)':'LOW (0)';controls();}
function fail(e){connected=false;el('access').textContent='Mất kết nối / lỗi';el('message').textContent=e.message;for(const n of ['fan1','fan2','pump','gas','flame','doorstate','dooraccess'])el(n).textContent='—';controls();}
async function refresh(){if(!key||busy)return;try{show(await request('/api/status'));}catch(e){fail(e);}}
async function command(q){if(busy)return;busy=true;controls();try{show(await request('/api/command?'+new URLSearchParams(q),'POST'));el('message').textContent='Đã nhận kết quả.';}catch(e){const message=e.message;try{show(await request('/api/status'));el('message').textContent=message;}catch(statusError){fail(statusError);el('message').textContent=message+' · '+statusError.message;}}finally{busy=false;controls();}}
el('connect').onclick=()=>{key=el('key').value.trim();el('message').textContent='';refresh();};
el('verified').onchange=el('polarity').onchange=el('doorverified').onchange=controls;
el('arm').onclick=()=>command({op:'arm',state:el('polarity').value});
el('off').onclick=()=>command({op:'off'});
el('doorarm').onclick=()=>command({op:'door_arm'});
el('doordisable').onclick=()=>command({op:'door_disable'});
el('dooropen').onclick=()=>command({op:'door',state:'open'});
el('doorclose').onclick=()=>command({op:'door',state:'closed'});
document.querySelectorAll('[data-dev]').forEach(b=>b.onclick=()=>command({op:'set',device:b.dataset.dev,state:b.dataset.state}));
setInterval(()=>{if(connected)refresh();},2000);
</script></body></html>)HTML";

public:
    void Init() {
        gpio_config_t relays{};
        relays.pin_bit_mask = (1ULL << 8) | (1ULL << 9) | (1ULL << 10);
        relays.mode = GPIO_MODE_INPUT;
        relay_pins_ok_ = gpio_config(&relays) == ESP_OK;

        ESP_LOGI(TAG, "Andy Smart Home SG90 PWM v2 (GPIO12)");
        gpio_config_t door{};
        door.pin_bit_mask = 1ULL << door_pin_;
        door.mode = GPIO_MODE_INPUT;
        door.pull_down_en = GPIO_PULLDOWN_ENABLE;
        const esp_err_t door_gpio_err = gpio_config(&door);
        door_pin_ok_ = door_gpio_err == ESP_OK;
        if (!door_pin_ok_) ESP_LOGE(TAG, "Door GPIO12 config: %s", esp_err_to_name(door_gpio_err));

        gpio_config_t flame{};
        flame.pin_bit_mask = 1ULL << 2;
        flame.mode = GPIO_MODE_INPUT;
        flame_ok_ = gpio_config(&flame) == ESP_OK;

        adc_oneshot_unit_init_cfg_t unit{};
        unit.unit_id = ADC_UNIT_1;
        if (adc_oneshot_new_unit(&unit, &adc_) == ESP_OK) {
            adc_oneshot_chan_cfg_t channel{};
            channel.atten = ADC_ATTEN_DB_12;
            channel.bitwidth = ADC_BITWIDTH_12;
            if (adc_oneshot_config_channel(adc_, ADC_CHANNEL_0, &channel) != ESP_OK) {
                adc_oneshot_del_unit(adc_);
                adc_ = nullptr;
            }
        } else {
            adc_ = nullptr;
        }

        esp_timer_create_args_t timer{};
        timer.callback = [](void* arg) { static_cast<SmartHomeController*>(arg)->CheckPumpTimeout(); };
        timer.arg = this;
        timer.dispatch_method = ESP_TIMER_TASK;
        timer.name = "andy_pump";
        if (esp_timer_create(&timer, &pump_timer_) == ESP_OK) {
            timer_ok_ = esp_timer_start_periodic(pump_timer_, 250000) == ESP_OK;
        }
        RegisterTools();
    }

    // Called only after the STA connects; separate port from XiaoZhi provisioning.
    void StartWeb(const std::string& ip) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            network_available_ = true;
        }
        if (server_) return;
        if (web_key_.empty()) {
            unsigned char random[16];
            char hex[33]{};
            esp_fill_random(random, sizeof(random));
            for (size_t i = 0; i < sizeof(random); ++i)
                snprintf(hex + i * 2, 3, "%02x", static_cast<unsigned>(random[i]));
            web_key_ = hex;
        }
        httpd_config_t config = HTTPD_DEFAULT_CONFIG();
        config.server_port = 8080;
        config.ctrl_port = 32769;
        config.stack_size = 6144;
        config.max_open_sockets = 3;
        config.lru_purge_enable = true;
        config.recv_wait_timeout = 3;
        config.send_wait_timeout = 3;
        if (httpd_start(&server_, &config) != ESP_OK) {
            server_ = nullptr;
            ESP_LOGE(TAG, "Web server could not start");
            return;
        }
        const auto route = [this](const char* path, httpd_method_t method, esp_err_t (*handler)(httpd_req_t*)) {
            httpd_uri_t uri{};
            uri.uri = path;
            uri.method = method;
            uri.handler = handler;
            uri.user_ctx = this;
            return httpd_register_uri_handler(server_, &uri) == ESP_OK;
        };
        if (!(route("/", HTTP_GET, Root) && route("/api/status", HTTP_GET, GetStatus) &&
              route("/api/command", HTTP_POST, Command))) {
            httpd_stop(server_);
            server_ = nullptr;
            ESP_LOGE(TAG, "Web routes could not be registered");
            return;
        }
        ESP_LOGI(TAG, "Web: http://%s:8080", ip.c_str());
        ESP_LOGI(TAG, "Local access key (changes each boot): %s", web_key_.c_str());
    }

    void NetworkLost() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            network_available_ = false;
            if (armed_) AllOffLocked();
            StopDoorLocked(true);
        }
        if (server_) {
            httpd_stop(server_);
            server_ = nullptr;
        }
    }
};
