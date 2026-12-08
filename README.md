# Mô phỏng Phần cứng Smart Locker CampusHub (v3: 5 Ngăn - Wokwi)

Dự án mô phỏng độc lập phần cứng điều khiển tủ đồ thông minh **5 ngăn** theo quy trình **2 pha** của CampusHub trên trình giả lập **Wokwi**.

* **Tag `v1.0.0`:** Phiên bản 2 ngăn cơ bản.
* **Tag `v2.0.0`:** Phiên bản 4 ngăn (`74HC595` + `CD74HC4067` + `HX711` + `HC-SR04`).
* **Bản `v3` (hiện tại - 5 ngăn):** Thiết kế tối ưu, dễ thao tác và đọc cân chính xác:
  * **Nối trực tiếp 5 cân `HX711 DT`** vào ESP32 (`GPIO 34, 35, 36, 39, 13`) + dùng `wait_ready_timeout()`, khắc phục triệt để lỗi cân hiện `0.00 kg`.
  * **Bỏ cảm biến siêu âm `HC-SR04`** để thao tác giả lập gọn hơn: mỗi ngăn chỉ cần gạt công tắc cửa và kéo thanh trượt cân.
  * **Mở rộng ngõ ra/vào bằng 3 IC số:** `2x 74HC595` (điều khiển 10 LED cho 5 ngăn + 4 hàng Keypad) và `1x 74HC165` (đọc 5 công tắc cửa).
  * **Kịch bản đơn giản:** Chọn trực tiếp ngăn `1–5` hoặc bấm `0` để tự chọn ngăn trống; mã PIN nhận đồ rút gọn còn **4 số** (`2222` cho Ngăn 2, `4444` cho Ngăn 4).

## 1. Cách chạy mô phỏng

### Cách A: Chạy trực tiếp trên VS Code (PlatformIO + Wokwi for VS Code) — *Khuyên dùng*
1. Mở thư mục `campushub-locker-sim` trong **VS Code** (đã cài extension **PlatformIO IDE** và **Wokwi Simulator**).
2. Chạy build firmware (hoặc bấm nút **Build** trên thanh trạng thái PlatformIO):
   ```bash
   pio run
   ```
   *(Lệnh này sẽ tạo `.pio/build/esp32dev/firmware.bin` và `firmware.elf` theo cấu hình [platformio.ini](file:///c:/personal/nh%C3%BAng/campushub-locker-sim/platformio.ini)).*
3. Mở file [diagram.json](file:///c:/personal/nh%C3%BAng/campushub-locker-sim/diagram.json) → bấm nút **Start Simulation (Play)** của Wokwi ngay trong VS Code (Wokwi tự đọc [wokwi.toml](file:///c:/personal/nh%C3%BAng/campushub-locker-sim/wokwi.toml)).

### Cách B: Chạy trên web Wokwi.com
1. Mở [wokwi.com](https://wokwi.com) → chọn **New Project** → **ESP32**.
2. Copy nội dung [sketch.ino](file:///c:/personal/nh%C3%BAng/campushub-locker-sim/sketch.ino) và [diagram.json](file:///c:/personal/nh%C3%BAng/campushub-locker-sim/diagram.json) dán vào các tab tương ứng trên Wokwi.
3. Vào **Library Manager** → bấm `+` → thêm **3 thư viện**:
   * `HX711 Arduino Library` (hoặc `HX711`)
   * `LiquidCrystal I2C`
   * `ESP32Servo`
4. Giữ 5 thanh trượt **HX711** ở `0 kg` khi bấm **Play** để ESP32 tự trừ bì (`tare()`).

## 2. Sơ đồ luồng hoạt động lý tưởng (Ideal Flow)

```mermaid
flowchart TD
    A["Chờ lệnh tại màn hình chính (IDLE)"] --> B{"Chọn chế độ"}
    B -->|"[A] Gửi / [C] Trả"| C["Chọn ngăn 1-5 hoặc 0 (Tự động)"]
    B -->|"[B] Nhận đồ"| D["Nhập PIN 4 số + #"]
    C --> E["Pha 1: Mở chốt Servo (90°) + Nháy LED Xanh + Đếm 60s"]
    D -->|"PIN đúng"| E
    D -->|"PIN sai"| A

    E --> F{"Kiểm tra trạng thái cửa & thời gian"}
    F -->|"Bấm * (Hủy)"| G["Khóa chốt (0°) + Hủy phiên"]
    F -->|"Hết 60s & Cửa vẫn MỞ"| H["Còi + LED Đỏ nháy cảnh báo: ĐÓNG CỬA!"]
    H -->|"Người dùng đóng cửa"| G
    F -->|"Hết 60s & Cửa đã ĐÓNG"| G
    G --> A

    F -->|"Người dùng Mở -> Đóng cửa"| I{"Pha 2: Kiểm tra cân HX711"}
    I -->|"Gửi/Trả: W >= 0.05 kg"| J["Khóa chốt (0°) + Sinh PIN 4 số + LED Đỏ"]
    I -->|"Nhận: W < 0.05 kg"| K["Khóa chốt (0°) + Trống ngăn + LED Xanh"]
    I -->|"Cân không hợp lệ"| L["Báo lỗi + Nháy LED Đỏ + Giữ chốt mở"]
    L --> F
    J --> A
    K --> A
```

## 3. Tài liệu hướng dẫn chi tiết
Xem hướng dẫn từng bước và sơ đồ luồng hiện tại tại [huong-dan-mo-phong-smart-locker-5-tu.md](file:///c:/personal/nh%C3%BAng/campushub-locker-sim/docs/huong-dan-mo-phong-smart-locker-5-tu.md).
