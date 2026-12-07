# Mô phỏng Phần cứng Smart Locker CampusHub (v2: 4 Ngăn - Wokwi)

Dự án mô phỏng độc lập phần cứng điều khiển tủ đồ thông minh **4 ngăn** theo quy trình **2 pha** của CampusHub, kết hợp **cả cân trọng lượng (HX711)**, **cảm biến siêu âm (HC-SR04)** và **8 LED báo trạng thái**.

* **Tag `v1.0.0`:** Phiên bản 2 ngăn cơ bản.
* **Tag `v2.0.0` (hiện tại):** Nâng cấp 4 ngăn thông minh với bus mở rộng `2x 74HC595` + `CD74HC4067` (16-channel MUX), tự động phân bổ ngăn trống, thêm chế độ Trả đồ thuê (`[C]`), chẩn đoán 4 ngăn (`[D]`) và timeout 60 giây.

## 1. Cách đưa lên Wokwi chạy ngay
1. Mở [wokwi.com](https://wokwi.com) → chọn **New Project** → **ESP32**.
2. Copy nội dung `sketch.ino` và `diagram.json` dán vào các tab tương ứng trên Wokwi.
3. Vào **Library Manager** → bấm `+` → tìm và thêm miễn phí 4 thư viện:
   * `HX711 Arduino Library` (hoặc `HX711`)
   * `LiquidCrystal I2C`
   * `Keypad`
   * `ESP32Servo`
4. Giữ 4 thanh trượt **HX711** ở `0 kg` khi bấm **Play** để ESP32 tự trừ bì (`tare()`).

## 2. Dữ liệu mặc định (Mock)
* **Ngăn 1 & Ngăn 3:** Đang **TRỐNG** (LED Xanh sáng).
* **Ngăn 2 & Ngăn 4:** Đang **CÓ ĐỒ** (LED Đỏ sáng) — PIN nhận đồ: Ngăn 2 = **`654321`**, Ngăn 4 = **`888888`**.
* **Mã đơn Gửi đồ (`[A]`):** `111111`, `222222`, `333333`, `444444` *(hệ thống tự chọn ngăn trống đầu tiên)*.
* **Mã đơn Trả đồ thuê (`[C]`):** `555555`, `777777` *(tự chọn ngăn trống đầu tiên)*.
* **Phím `[D]`:** Quét nhanh tình trạng cân, siêu âm và cửa của cả 4 ngăn.
