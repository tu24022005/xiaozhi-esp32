#pragma once

// Andy Smart Home: low-voltage demonstration only. Hardware relay polarity
// MUST be confirmed by the owner; GPIOs remain inputs until web arming.
#include "mcp_server.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <cstdlib>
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
#include <esp_mac.h>
#include <nvs.h>
#include <mdns.h>
#include <functional>
#include <utility>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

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

    // Active-high external buzzer driver, with hardware pulldown. This is a
    // supervised educational model, NOT a fire/gas detection or suppression system.
    static constexpr gpio_num_t buzzer_pin_ = GPIO_NUM_11;
    static constexpr int64_t demo_pump_us_ = 5LL * 1000 * 1000;
    static constexpr int gas_hysteresis_ = 100;
    bool buzzer_pin_ok_ = false, buzzer_fault_ = false, buzzer_on_ = false;
    bool alarm_armed_ = false, gas_alarm_ = false, gas_fault_ = false, flame_alarm_ = false;
    int gas_threshold_ = -1, flame_active_ = -1;
    unsigned gas_count_ = 0, flame_count_ = 0, gas_valid_count_ = 0;
    int64_t buzzer_test_deadline_ = 0;
    bool pump_demo_armed_ = false, auto_pump_running_ = false;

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
    std::string device_id_;
    std::mutex key_mutex_;
    bool mdns_started_ = false;
    bool wifi_setup_pending_ = false;
    std::function<void()> wifi_setup_callback_;

    static std::string GenerateKey() {
        unsigned char random[16];
        char hex[33]{};
        esp_fill_random(random, sizeof(random));
        for (size_t i = 0; i < sizeof(random); ++i)
            snprintf(hex + i * 2, 3, "%02x", static_cast<unsigned>(random[i]));
        return hex;
    }

    static bool ValidKey(const std::string& s) {
        if (s.size() != 32) return false;
        for (char ch : s) if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
        return true;
    }

    bool LoadPairKey() {
        std::lock_guard<std::mutex> lock(key_mutex_);
        if (ValidKey(web_key_)) return true;
        nvs_handle_t nvs{};
        if (nvs_open("andy_home", NVS_READWRITE, &nvs) != ESP_OK) return false;
        char key[33]{};
        size_t size = sizeof(key);
        if (nvs_get_str(nvs, "pair_key", key, &size) == ESP_OK && size == sizeof(key) &&
            ValidKey(key)) {
            web_key_ = key;
            nvs_close(nvs);
            return true;
        }
        std::string fresh = GenerateKey();
        bool ok = nvs_set_str(nvs, "pair_key", fresh.c_str()) == ESP_OK && nvs_commit(nvs) == ESP_OK;
        nvs_close(nvs);
        if (ok) web_key_ = fresh;
        return ok;
    }

    bool RotatePairKey() {
        std::lock_guard<std::mutex> lock(key_mutex_);
        nvs_handle_t nvs{};
        if (nvs_open("andy_home", NVS_READWRITE, &nvs) != ESP_OK) return false;
        std::string fresh = GenerateKey();
        bool ok = nvs_set_str(nvs, "pair_key", fresh.c_str()) == ESP_OK && nvs_commit(nvs) == ESP_OK;
        nvs_close(nvs);
        if (ok) {
            web_key_ = fresh;
            ESP_LOGI(TAG, "New local pairing key (private): %s", web_key_.c_str());
        }
        return ok;
    }

    bool InitIdentity() {
        if (!device_id_.empty()) return true;
        uint8_t mac[6]{};
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) return false;
        char name[32]{};
        snprintf(name, sizeof(name), "andy-%02x%02x%02x", mac[3], mac[4], mac[5]);
        device_id_ = name;
        return true;
    }

    void StartDiscovery() {
        if (mdns_started_) return;
        if (mdns_init() != ESP_OK) {
            ESP_LOGW(TAG, "mDNS unavailable; use IP");
            return;
        }
        if (mdns_hostname_set(device_id_.c_str()) != ESP_OK ||
            mdns_instance_name_set(device_id_.c_str()) != ESP_OK ||
            mdns_service_add(device_id_.c_str(), "_andyhome", "_tcp", 8080, nullptr, 0) != ESP_OK) {
            mdns_free();
            ESP_LOGW(TAG, "mDNS registration failed; use IP");
            return;
        }
        mdns_started_ = true;
        ESP_LOGI(TAG, "Web hostname: http://%s.local:8080", device_id_.c_str());
    }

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
            if (!on) { pump_deadline_ = 0; auto_pump_running_ = false; }
        }
        on_[i] = on;
        return true;
    }

    bool AllOffLocked() {
        pump_demo_armed_ = false;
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

    int ReadGasLocked() {
        int value = -1;
        if (adc_ && adc_oneshot_read(adc_, ADC_CHANNEL_0, &value) != ESP_OK) value = -1;
        return value;
    }

    static bool GasValid(int v) { return v > 0 && v < 4095; }

    static void Debounce(bool desired, bool& state, unsigned& count) {
        if (desired == state) { count = 0; return; }
        if (++count >= 3) { state = desired; count = 0; }
    }

    bool WriteBuzzerLocked(bool on) {
        if (!buzzer_pin_ok_ || buzzer_fault_) return false;
        if (gpio_set_level(buzzer_pin_, on ? 1 : 0) != ESP_OK) {
            buzzer_fault_ = true;
            buzzer_on_ = false;
            gpio_set_level(buzzer_pin_, 0);
            ESP_LOGE(TAG, "Buzzer GPIO11 write failed");
            return false;
        }
        buzzer_on_ = on;
        return true;
    }

    ToolResult ConfigureAlarm(int flame, int threshold) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!network_available_ || !timer_ok_ || !buzzer_pin_ok_ || buzzer_fault_ || alarm_armed_)
            return std::unexpected(std::string("Không thể cấp quyền cảnh báo; kiểm tra GPIO11, mạng và timer hoặc tắt cấu hình cũ."));
        if (flame != -1 && (flame < 0 || flame > 1 || !flame_ok_ || gpio_get_level(GPIO_NUM_2) == flame))
            return std::unexpected(std::string("Hãy chọn mức kích hoạt DO đối lập với mức không kích ở điều kiện thử ban đầu."));
        if (threshold != -1) {
            const int raw = ReadGasLocked();
            if (threshold <= gas_hysteresis_ || threshold >= 4095 || !GasValid(raw) ||
                raw >= threshold - gas_hysteresis_)
                return std::unexpected(std::string("MQ-2 cần giá trị nền hợp lệ 1..4094, thấp hơn ngưỡng thử ít nhất 100. Sửa dây/chia áp và đo lại trước."));
        }
        if (!WriteBuzzerLocked(false)) return std::unexpected(std::string("GPIO còi lỗi."));
        gas_threshold_ = threshold;
        flame_active_ = flame;
        gas_alarm_ = gas_fault_ = flame_alarm_ = false;
        gas_count_ = flame_count_ = gas_valid_count_ = 0;
        buzzer_test_deadline_ = 0;
        alarm_armed_ = true;
        ESP_LOGI(TAG, "Demo alert armed: gas=%d flame=%d GPIO11", threshold, flame);
        return ReturnValue{std::string("Đã bật giám sát tín hiệu mô hình, không phải thiết bị báo cháy/gas đạt chuẩn.")};
    }

    ToolResult DisableAlarm() {
        std::lock_guard<std::mutex> lock(mutex_);
        alarm_armed_ = false;
        pump_demo_armed_ = false;
        gas_alarm_ = gas_fault_ = flame_alarm_ = false;
        gas_threshold_ = flame_active_ = -1;
        buzzer_test_deadline_ = 0;
        bool ok = WriteBuzzerLocked(false);
        if (auto_pump_running_ && !DriveLocked(2, false)) ok = false;
        if (!ok) return std::unexpected(std::string("Không xác nhận được đầu ra tắt. Ngắt nguồn còi/bơm."));
        return ReturnValue{std::string("Đã ngắt giám sát mô hình và còi.")};
    }

    ToolResult TestBuzzer() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!alarm_armed_ || !network_available_ || !timer_ok_ || buzzer_fault_ || !buzzer_pin_ok_)
            return std::unexpected(std::string("Chưa cấp quyền còi hoặc có lỗi GPIO."));
        buzzer_test_deadline_ = esp_timer_get_time() + 2000000;
        return ReturnValue{std::string("Đã yêu cầu thử còi khoảng 2 giây.")};
    }

    ToolResult ArmPumpDemo() {
        std::lock_guard<std::mutex> lock(mutex_);
        const int raw = ReadGasLocked();
        if (!network_available_ || !armed_ || !timer_ok_ || !alarm_armed_ || buzzer_fault_ ||
            gas_threshold_ < 0 || flame_active_ < 0 || !GasValid(raw) ||
            raw >= gas_threshold_ - gas_hysteresis_ || gas_alarm_ || gas_fault_ ||
            flame_alarm_ || gpio_get_level(GPIO_NUM_2) == flame_active_ || on_[2] || pump_demo_armed_)
            return std::unexpected(std::string("Chỉ cho phép một lần thử bơm khi relay/còi/sensor đã cấu hình, gas nền hợp lệ và DO lửa chưa kích hoạt."));
        pump_demo_armed_ = true;
        return ReturnValue{std::string("Đã cho phép một lần thử bơm nước DC tối đa 5 giây bằng tín hiệu lửa giả lập.")};
    }

    ToolResult CancelPumpDemo() {
        std::lock_guard<std::mutex> lock(mutex_);
        pump_demo_armed_ = false;
        if (auto_pump_running_ && !DriveLocked(2, false))
            return std::unexpected(std::string("Lỗi tắt tín hiệu bơm. Ngắt nguồn tải."));
        return ReturnValue{std::string("Đã hủy chế độ bơm mô hình.")};
    }

    void TickAlarmLocked(int64_t now) {
        if (!alarm_armed_) {
            if (auto_pump_running_) DriveLocked(2, false);
            return;
        }
        const bool flame_before = flame_alarm_;
        const int gas_sample = gas_threshold_ >= 0 ? ReadGasLocked() : -1;
        if (gas_threshold_ >= 0) {
            const int v = gas_sample;
            if (!GasValid(v)) {
                gas_fault_ = true;
                gas_valid_count_ = gas_count_ = 0;
            } else {
                if (gas_valid_count_ < 3) ++gas_valid_count_;
                if (gas_valid_count_ >= 3) gas_fault_ = false;
                Debounce(gas_alarm_ ? v >= gas_threshold_ - gas_hysteresis_ : v >= gas_threshold_,
                         gas_alarm_, gas_count_);
            }
        }
        if (flame_active_ >= 0 && flame_ok_)
            Debounce(gpio_get_level(GPIO_NUM_2) == flame_active_, flame_alarm_, flame_count_);

        const bool gas_block = gas_alarm_ || gas_fault_;
        const bool gas_healthy_now = gas_threshold_ >= 0 && GasValid(gas_sample) &&
            gas_sample < gas_threshold_ - gas_hysteresis_ && !gas_block;
        if (gas_block || buzzer_fault_ || !network_available_) pump_demo_armed_ = false;
        if (auto_pump_running_ && (!flame_alarm_ || !gas_healthy_now || buzzer_fault_ || !network_available_))
            DriveLocked(2, false);

        if (pump_demo_armed_ && !flame_before && flame_alarm_) {
            pump_demo_armed_ = false; // one supervised pulse, never retriggers without local approval
            if (network_available_ && armed_ && timer_ok_ && !on_[2] && gas_healthy_now &&
                !buzzer_fault_ && DriveLocked(2, true)) {
                auto_pump_running_ = true;
                pump_deadline_ = now + demo_pump_us_;
                ESP_LOGI(TAG, "Demo flame signal: pump ON for at most 5s");
            }
        }
        if (buzzer_test_deadline_ && now >= buzzer_test_deadline_) buzzer_test_deadline_ = 0;
        const bool warn = flame_alarm_ || gas_alarm_ || gas_fault_ || buzzer_test_deadline_ != 0;
        const bool pulse = warn && ((now / 250000) % 2 == 0);
        if (buzzer_on_ != pulse && !WriteBuzzerLocked(pulse)) {
            pump_demo_armed_ = false;
            if (auto_pump_running_) DriveLocked(2, false);
        }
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
        TickAlarmLocked(esp_timer_get_time());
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
        if (on && alarm_armed_ && (gas_alarm_ || gas_fault_))
            return std::unexpected(std::string("Đang cảnh báo tín hiệu gas hoặc lỗi đọc; không bật tải."));
        if (i == 2) pump_demo_armed_ = false;
        if (i == 2 && auto_pump_running_ && on)
            return std::unexpected(std::string("Bơm đang chạy chế độ thử tự động; đợi tự ngắt hoặc tắt bơm."));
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
        const int gas = ReadGasLocked();
        const int flame = flame_ok_ ? gpio_get_level(GPIO_NUM_2) : -1;
        char out[920];
        snprintf(out, sizeof(out),
                 "{\"armed\":%s,\"relay_active_low\":%s,\"fan1\":%s,\"fan2\":%s,"
                 "\"pump\":%s,\"gas_raw\":%d,\"flame_do\":%d,\"pump_timer_ok\":%s,"
                 "\"sensor_calibrated\":false,\"physical_feedback\":false,"
                 "\"door_armed\":%s,\"door_target\":\"%s\",\"door_pulsing\":%s,\"door_fault\":%s,"
                 "\"alarm_armed\":%s,\"gas_threshold\":%d,\"gas_alarm\":%s,\"gas_fault\":%s,"
                 "\"flame_active\":%d,\"flame_alarm\":%s,\"buzzer_on\":%s,\"buzzer_fault\":%s,"
                 "\"pump_demo_armed\":%s,\"auto_pump_running\":%s}",
                 Bool(armed_), Bool(active_low_), Bool(on_[0]), Bool(on_[1]),
                 Bool(on_[2]), gas, flame, Bool(timer_ok_), Bool(door_armed_),
                 door_target_ < 0 ? "unknown" : door_target_ == 1 ? "open" : "closed",
                 Bool(door_deadline_ != 0), Bool(door_fault_), Bool(alarm_armed_),
                 gas_threshold_, Bool(gas_alarm_), Bool(gas_fault_), flame_active_, Bool(flame_alarm_),
                 Bool(buzzer_on_), Bool(buzzer_fault_), Bool(pump_demo_armed_), Bool(auto_pump_running_));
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
            "Các cờ gas_alarm, flame_alarm, gas_fault là tín hiệu mô hình theo ngưỡng/cực tính do người dùng chọn trên Web; "
            "buzzer_on chỉ là lệnh GPIO, auto_pump_running là bơm thử nghiệm. "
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

    bool Authorized(httpd_req_t* r) {
        std::lock_guard<std::mutex> lock(key_mutex_);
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

    static esp_err_t Info(httpd_req_t* r) {
        auto& self = Self(r);
        return Reply(r, "200 OK", "application/json",
            std::string("{\"product\":\"andy-home-v2\",\"id\":\"") + self.device_id_ +
            "\",\"port\":8080}");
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
        if (action == "wifi_setup") {
            if (!self.RequestWifiSetup()) return Reply(r, "409 Conflict", "text/plain; charset=utf-8",
                "Không thể chuyển chế độ Wi-Fi; ngắt nguồn tải, kiểm tra lỗi và thử lại.");
            return Reply(r, "200 OK", "application/json", "{\"wifi_setup\":true}");
        }
        if (action == "rotate_key") {
            if (!self.RotatePairKey()) return Reply(r, "500 Internal Server Error", "text/plain; charset=utf-8",
                "Không lưu được mã mới. Mã hiện tại vẫn được giữ.");
            return Reply(r, "200 OK", "application/json", "{\"rotated\":true}");
        }
        if (action == "arm") {
            if (httpd_query_key_value(query, "state", state, sizeof(state)) != ESP_OK ||
                (strcmp(state, "low") != 0 && strcmp(state, "high") != 0))
                return Reply(r, "400 Bad Request", "text/plain", "Choose low or high.");
            return self.Arm(strcmp(state, "low") == 0)
                ? Reply(r, "200 OK", "application/json", self.Status())
                : Reply(r, "409 Conflict", "text/plain; charset=utf-8", "Không thể cấp quyền hoặc đã cấp quyền. Khởi động lại để đổi mức kích.");
        }
        if (action == "alarm_config") {
            char flame_arg[8]{}, gas_arg[12]{};
            if (httpd_query_key_value(query, "flame", flame_arg, sizeof(flame_arg)) != ESP_OK ||
                httpd_query_key_value(query, "gas", gas_arg, sizeof(gas_arg)) != ESP_OK)
                return Reply(r, "400 Bad Request", "text/plain", "Missing alarm settings.");
            int flame = -1, threshold = -1;
            if (strcmp(flame_arg, "low") == 0) flame = 0;
            else if (strcmp(flame_arg, "high") == 0) flame = 1;
            else if (strcmp(flame_arg, "off") != 0)
                return Reply(r, "400 Bad Request", "text/plain", "Invalid flame polarity.");
            if (strcmp(gas_arg, "off") != 0) {
                char* end = nullptr;
                const long n = strtol(gas_arg, &end, 10);
                if (end == gas_arg || *end != '\0' || n <= gas_hysteresis_ || n >= 4095)
                    return Reply(r, "400 Bad Request", "text/plain", "Invalid gas threshold.");
                threshold = static_cast<int>(n);
            }
            auto result = self.ConfigureAlarm(flame, threshold);
            if (!result) return Reply(r, "409 Conflict", "text/plain; charset=utf-8", result.error());
        } else if (action == "alarm_off" || action == "beep" || action == "pump_demo" || action == "pump_cancel") {
            auto result = action == "alarm_off" ? self.DisableAlarm() : action == "beep" ? self.TestBuzzer() :
                          action == "pump_demo" ? self.ArmPumpDemo() : self.CancelPumpDemo();
            if (!result) return Reply(r, "409 Conflict", "text/plain; charset=utf-8", result.error());
        } else if (action == "door_arm") {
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
<h1>Andy Smart Home</h1><p>ESP32-S3 · V2 · Đồng bộ nội bộ</p>
<section><h2>Kết nối</h2><label for="key">Mã truy cập (Serial Monitor)</label>
<input type="password" id="key" autocomplete="off" maxlength="32" placeholder="32 ký tự HEX">
<p><label><input type="checkbox" id="remember"> Ghi nhớ mã trên thiết bị cá nhân này</label></p>
<div class="actions"><button id="connect">Kết nối</button><button id="logout" class="danger">Quên mã / đăng xuất</button></div>
<p id="access">Chưa xác thực</p><p class="muted">Mã ghép nối giữ qua khởi động lại. Chỉ dùng Wi-Fi riêng tin cậy; HTTP không mã hóa. Không chuyển tiếp cổng ra Internet.</p></section>
<section><h2>Mạng và ghép nối</h2>
<p id="deviceurl">Đang đọc tên thiết bị…</p><p class="muted">Dùng tên .local trên PC nếu mạng hỗ trợ mDNS. App V2 tìm thiết bị tự động. Trạng thái cập nhật khoảng mỗi giây.</p>
<div class="actions"><button id="wifisetup" disabled>Đổi Wi-Fi</button><button id="rotatekey" class="danger" disabled>Đổi mã ghép nối</button></div>
<div id="wifihelp" hidden><p>ESP32 đang mở Wi-Fi cấu hình Xiaozhi-… . Kết nối điện thoại/máy tính vào điểm phát này rồi mở trang cấu hình: nhập Wi-Fi 2,4 GHz mới, sau đó kết nối lại mạng mới và tìm Andy.</p><p><a style="color:var(--green)" href="http://192.168.4.1/">Mở trang cấu hình Wi-Fi</a></p><p>Trong app, dùng nút Cấu hình Wi-Fi để mở trang này riêng.</p></div>
</section>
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
<section><h2>Cảnh báo mô hình · Còi GPIO11</h2>
<p class="muted">Chỉ thử với tín hiệu giả lập. Không thay hệ báo cháy/gas đạt chuẩn. Dùng còi chủ động, driver mức HIGH và kéo xuống phần cứng.</p>
<label for="flamecfg">Mức kích hoạt DO lửa (đã xác minh)</label><select id="flamecfg"><option value="off">Chưa thiết lập / tắt</option><option value="low">LOW (0)</option><option value="high">HIGH (1)</option></select>
<p><label for="gascfg">Ngưỡng ADC thử MQ-2 (101–4094)</label><input id="gascfg" type="number" min="101" max="4094" step="1" placeholder="Bỏ trống = tắt"></p>
<p class="muted">Giá trị ADC thô, không phải ppm. Nền phải hợp lệ và thấp hơn ngưỡng ít nhất 100. Nếu 4095, kiểm tra nguồn và chia áp trước.</p>
<p><label><input type="checkbox" id="alarmverified"> Đã kiểm tra driver còi 3,3V, cảm biến và chỉ thử tín hiệu mô hình.</label></p>
<div class="actions"><button id="alarmarm" disabled>Bật giám sát</button><button id="alarmoff" class="danger" disabled>Tắt giám sát</button><button id="beeptest" disabled>Thử còi 2 giây</button></div>
<p id="alarmstatus">—</p><div class="state" id="alertstate">—</div>
<h2>Bơm nước thử nghiệm theo tín hiệu lửa</h2>
<p class="muted">Một lần chạy tối đa 5 giây trong khay nước mô hình, chỉ dùng tín hiệu giả lập, không có lửa/gas thật hoặc điện lưới. Không tự kích khi gas báo lỗi/cảnh báo. Tắt khi mất Wi-Fi hoặc tín hiệu hết.</p>
<p><label><input type="checkbox" id="pumpverified"> Đã kiểm tra relay IN3, bơm DC có nước, người giám sát và nguồn tải an toàn.</label></p>
<div class="actions"><button id="pumpdemo" disabled>Cho phép một lần thử</button><button id="pumpcancel" class="danger" disabled>Hủy thử bơm</button></div><p id="pumpdemostate">—</p></section>
<section><h2>Cảm biến</h2><div class="grid">
<div><p>MQ-2 · ADC thô</p><div class="state" id="gas">—</div></div>
<div><p>Cảm biến lửa · mức DO</p><div class="state" id="flame">—</div></div></div>
<p class="muted">Chưa hiệu chuẩn; không kết luận nồng độ gas, phát hiện lửa hay an toàn. Đây là mô hình học tập, không thay cho hệ báo cháy/báo gas đạt chuẩn.</p></section>
<p role="status" id="message"></p></main>
<script>
const el=id=>document.getElementById(id);let key='',connected=false,armed=false,busy=false,doorArmed=false,doorPulsing=false,doorFault=false,alarmArmed=false,buzzerFault=false,pumpDemo=false,autoPump=false,gasConfigured=false,flameConfigured=false,gasBlocked=false,wifiSwitching=false;
function controls(){el('arm').disabled=busy||!connected||armed||!el('verified').checked||!el('polarity').value;
el('off').disabled=busy||!connected||!armed;document.querySelectorAll('[data-dev]').forEach(b=>b.disabled=busy||!connected||!armed);
el('doorarm').disabled=busy||!connected||doorArmed||doorFault||!el('doorverified').checked;
el('doordisable').disabled=busy||!connected||!doorArmed;
el('dooropen').disabled=el('doorclose').disabled=busy||!connected||!doorArmed||doorPulsing||doorFault;
el('alarmarm').disabled=busy||!connected||alarmArmed||buzzerFault||!el('alarmverified').checked;
el('alarmoff').disabled=busy||!connected||!alarmArmed;
el('beeptest').disabled=busy||!connected||!alarmArmed||buzzerFault;
el('pumpdemo').disabled=busy||!connected||!armed||!alarmArmed||!gasConfigured||!flameConfigured||gasBlocked||buzzerFault||pumpDemo||autoPump||!el('pumpverified').checked;
el('pumpcancel').disabled=busy||!connected||(!pumpDemo&&!autoPump);el('wifisetup').disabled=busy||!connected||wifiSwitching;el('rotatekey').disabled=busy||!connected||wifiSwitching;}
async function request(path,method='GET'){const r=await fetch(path,{method,headers:{'X-Andy-Key':key},cache:'no-store'});if(!r.ok){const e=Error(await r.text());e.status=r.status;throw e;}return r.json();}
function show(s){connected=true;armed=s.armed;doorArmed=s.door_armed;doorPulsing=s.door_pulsing;doorFault=s.door_fault;alarmArmed=s.alarm_armed;buzzerFault=s.buzzer_fault;pumpDemo=s.pump_demo_armed;autoPump=s.auto_pump_running;gasConfigured=s.gas_threshold>=0;flameConfigured=s.flame_active>=0;gasBlocked=s.gas_alarm||s.gas_fault;el('access').textContent='Đã kết nối';el('relaystate').textContent=armed?'Đã cấp quyền · '+(s.relay_active_low?'LOW bật':'HIGH bật'):'Relay chưa cấp quyền.';
for(const n of ['fan1','fan2','pump']){el(n).textContent=!armed?'Chưa cấp quyền':s[n]?'BẬT':'TẮT';el(n).classList.toggle('off',!s[n]);}
el('dooraccess').textContent=doorFault?'Lỗi servo · kiểm tra nguồn và reset':doorArmed?'Đã cấp quyền servo':'Servo chưa cấp quyền.';
el('doorstate').textContent=(s.door_target==='open'?'Lệnh cuối: MỞ':s.door_target==='closed'?'Lệnh cuối: ĐÓNG':'Chưa có lệnh')+(doorPulsing?' · đang phát PWM':'');
el('alarmstatus').textContent=(alarmArmed?'Đã bật giám sát · gas: '+(gasConfigured?'ADC ≥ '+s.gas_threshold:'tắt')+' · lửa: '+(flameConfigured?'DO '+s.flame_active:'tắt'):'Giám sát chưa bật')+(buzzerFault?' · lỗi GPIO còi':'');
const alerts=[];if(s.gas_fault)alerts.push('MQ-2 lỗi / ngoài dải');if(s.gas_alarm)alerts.push('Tín hiệu gas vượt ngưỡng');if(s.flame_alarm)alerts.push('Tín hiệu DO lửa kích hoạt');
el('alertstate').textContent=alerts.length?alerts.join(' · '):alarmArmed?'Chưa có tín hiệu cảnh báo':'Chưa thiết lập';if(s.buzzer_on)el('alertstate').textContent+=' · Còi đang phát';
el('pumpdemostate').textContent=autoPump?'Đang bật bơm thử (≤ 5 giây)':pumpDemo?'Đã cho phép một lần thử':'Chưa cho phép / đã kết thúc';
el('gas').textContent=s.gas_raw<0?'Chưa đọc':s.gas_raw+' / 4095';el('flame').textContent=s.flame_do<0?'Chưa đọc':s.flame_do?'HIGH (1)':'LOW (0)';controls();}
function fail(e){connected=false;el('access').textContent='Mất kết nối / lỗi';el('message').textContent=e.message;for(const n of ['fan1','fan2','pump','gas','flame','doorstate','dooraccess','alarmstatus','alertstate','pumpdemostate'])el(n).textContent='—';controls();}
async function refresh(){if(!key||busy||wifiSwitching)return;const current=key;try{const s=await request('/api/status');if(key!==current)return;show(s);if(el('remember').checked){try{localStorage.setItem('andy-pair-key',key);}catch(e){}}}catch(e){if(key===current){if(e.status===401){forget();el('message').textContent='Mã ghép nối không đúng hoặc đã được đổi.';}else fail(e);}}}
function forget(){key='';connected=false;el('key').value='';el('remember').checked=false;try{localStorage.removeItem('andy-pair-key');}catch(e){}fail(Error('Đã quên mã trên thiết bị này.'));}
async function wifiSetup(){if(!connected||busy||wifiSwitching)return;
if(!confirm('Ngắt nguồn tải và kiểm tra an toàn. ESP32 sẽ rời mạng hiện tại, tắt lệnh tải và mở Wi-Fi cấu hình. Tiếp tục?'))return;
busy=true;controls();try{await request('/api/command?op=wifi_setup','POST');wifiSwitching=true;connected=false;el('wifihelp').hidden=false;el('access').textContent='Đang chuyển sang Wi-Fi cấu hình';el('message').textContent='Kết nối Wi-Fi Xiaozhi rồi mở trang cấu hình.';}catch(e){el('message').textContent=e.message;}finally{busy=false;controls();}}
async function rotateKey(){if(!connected||busy||wifiSwitching)return;if(!confirm('Tất cả app và máy tính sẽ cần mã mới in trong Serial Monitor. Tiếp tục?'))return;busy=true;controls();try{await request('/api/command?op=rotate_key','POST');forget();el('message').textContent='Đã đổi mã. Đọc mã mới trong Serial Monitor.';}catch(e){el('message').textContent=e.message;}finally{busy=false;controls();}}
async function command(q){if(busy)return;busy=true;controls();try{show(await request('/api/command?'+new URLSearchParams(q),'POST'));el('message').textContent='Đã nhận kết quả.';}catch(e){const message=e.message;try{show(await request('/api/status'));el('message').textContent=message;}catch(statusError){fail(statusError);el('message').textContent=message+' · '+statusError.message;}}finally{busy=false;controls();}}
el('connect').onclick=()=>{key=el('key').value.trim().toLowerCase();el('message').textContent='';wifiSwitching=false;if(!el('remember').checked){try{localStorage.removeItem('andy-pair-key');}catch(e){}}refresh();};
el('logout').onclick=forget;el('wifisetup').onclick=wifiSetup;el('rotatekey').onclick=rotateKey;
el('remember').onchange=()=>{if(!el('remember').checked){try{localStorage.removeItem('andy-pair-key');}catch(e){}}else if(connected&&key){try{localStorage.setItem('andy-pair-key',key);}catch(e){}}};
el('verified').onchange=el('polarity').onchange=el('doorverified').onchange=el('alarmverified').onchange=el('pumpverified').onchange=controls;
el('arm').onclick=()=>command({op:'arm',state:el('polarity').value});
el('off').onclick=()=>command({op:'off'});
el('doorarm').onclick=()=>command({op:'door_arm'});
el('doordisable').onclick=()=>command({op:'door_disable'});
el('dooropen').onclick=()=>command({op:'door',state:'open'});
el('doorclose').onclick=()=>command({op:'door',state:'closed'});
el('alarmarm').onclick=()=>{const raw=el('gascfg').value.trim();if(raw&&(!/^\d+$/.test(raw)||Number(raw)<101||Number(raw)>4094)){el('message').textContent='Ngưỡng ADC không hợp lệ.';return;}command({op:'alarm_config',flame:el('flamecfg').value,gas:raw||'off'});};
el('alarmoff').onclick=()=>command({op:'alarm_off'});
el('beeptest').onclick=()=>command({op:'beep'});
el('pumpdemo').onclick=()=>command({op:'pump_demo'});
el('pumpcancel').onclick=()=>command({op:'pump_cancel'});
document.querySelectorAll('[data-dev]').forEach(b=>b.onclick=()=>command({op:'set',device:b.dataset.dev,state:b.dataset.state}));
setInterval(()=>{if(key&&!wifiSwitching)refresh();},1000);
(async()=>{try{let r=await fetch('/api/info',{cache:'no-store'});if(r.ok){let data=await r.json();el('deviceurl').textContent='http://'+data.id+'.local:8080';}}catch(e){}try{const saved=localStorage.getItem('andy-pair-key');if(saved&&/^[a-f0-9]{32}$/.test(saved)&&!key){el('key').value=saved;el('remember').checked=true;el('connect').click();}}catch(e){}})();
</script></body></html>)HTML";

public:
    void SetWifiSetupCallback(std::function<void()> cb) { wifi_setup_callback_ = std::move(cb); }

    bool RequestWifiSetup() {
        if (!wifi_setup_callback_) return false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (wifi_setup_pending_) return false;
            if (armed_ && !AllOffLocked()) return false;
            if (!StopDoorLocked(true)) return false;
            pump_demo_armed_ = false;
            armed_ = false;
            network_available_ = false;
            wifi_setup_pending_ = true;
        }
        if (xTaskCreate([](void* arg) {
                auto* self = static_cast<SmartHomeController*>(arg);
                vTaskDelay(pdMS_TO_TICKS(900)); // allow HTTP response before disconnect
                self->wifi_setup_callback_();
                vTaskDelete(nullptr);
            }, "andy_wifi_setup", 4096, this, 2, nullptr) != pdPASS) {
            std::lock_guard<std::mutex> lock(mutex_);
            wifi_setup_pending_ = false;
            network_available_ = true;
            return false;
        }
        return true;
    }

    void Init() {
        gpio_config_t relays{};
        relays.pin_bit_mask = (1ULL << 8) | (1ULL << 9) | (1ULL << 10);
        relays.mode = GPIO_MODE_INPUT;
        relay_pins_ok_ = gpio_config(&relays) == ESP_OK;

        ESP_LOGI(TAG, "Andy Smart Home SG90 PWM v2 (GPIO12)");
        gpio_config_t buzzer{};
        buzzer.pin_bit_mask = 1ULL << buzzer_pin_;
        buzzer.mode = GPIO_MODE_INPUT;
        buzzer.pull_down_en = GPIO_PULLDOWN_ENABLE;
        buzzer_pin_ok_ = gpio_config(&buzzer) == ESP_OK &&
            gpio_set_level(buzzer_pin_, 0) == ESP_OK &&
            gpio_set_direction(buzzer_pin_, GPIO_MODE_OUTPUT) == ESP_OK;
        if (!buzzer_pin_ok_) ESP_LOGE(TAG, "Buzzer GPIO11 config failed");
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
            wifi_setup_pending_ = false;
        }
        if (server_) return;
        if (!InitIdentity() || !LoadPairKey()) {
            ESP_LOGE(TAG, "Cannot load persistent pairing key/identity; refusing web server");
            return;
        }
        httpd_config_t config = HTTPD_DEFAULT_CONFIG();
        config.server_port = 8080;
        config.ctrl_port = 32769;
        config.stack_size = 6144;
        config.max_open_sockets = 4;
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
              route("/api/command", HTTP_POST, Command) && route("/api/info", HTTP_GET, Info))) {
            httpd_stop(server_);
            server_ = nullptr;
            ESP_LOGE(TAG, "Web routes could not be registered");
            return;
        }
        StartDiscovery();
        ESP_LOGI(TAG, "Web: http://%s:8080", ip.c_str());
        {
            std::lock_guard<std::mutex> lock(key_mutex_);
            ESP_LOGI(TAG, "Local pairing key (persistent, private): %s", web_key_.c_str());
        }
    }

    void NetworkLost() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            network_available_ = false;
            pump_demo_armed_ = false;
            if (armed_) AllOffLocked();
            StopDoorLocked(true);
        }
        if (server_) {
            httpd_stop(server_);
            server_ = nullptr;
        }
    }
};
