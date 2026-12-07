# Hướng Dẫn Mô Phỏng Phần Cứng Smart Locker CampusHub (v2: 4 Ngăn - Wokwi)

Tài liệu này hướng dẫn cách chạy và kiểm thử mô hình phần cứng **tủ đồ thông minh 4 ngăn** của CampusHub trên trình giả lập **Wokwi** (chạy độc lập, chưa cần kết nối Backend/WiFi).

---

## 1. Thành phần linh kiện trong mạch

| Tên linh kiện trên Wokwi | Tên gọi dễ hiểu | Vai trò trong tủ đồ thông minh |
| :--- | :--- | :--- |
| **ESP32 DevKit C V4** (`esp`) | Vi điều khiển trung tâm | Điều khiển toàn bộ tủ, đọc bàn phím, xử lý cảm biến và hiển thị LCD |
| **LCD 20x4 I2C** (`lcd`) | Màn hình hiển thị Kiosk | Hiện trạng thái 4 ngăn, mã đang nhập, đồng hồ đếm ngược 60s, thông số cân/siêu âm |
| **Membrane Keypad 4x4** (`keypad`) | Bàn phím ma trận | `A` Gửi đồ, `B` Nhận đồ, `C` Trả đồ thuê, `D` Kiểm tra 4 ngăn, `#` OK, `*` Hủy |
| **Buzzer** (`buzzer`) | Còi báo âm thanh | Kêu "bíp" khi thao tác, kêu cảnh báo khi lỗi cảm biến hoặc hết giờ |
| **2x 74HC595** (`sr_led`, `sr_mux`) | IC dịch thanh ghi mở rộng ngõ ra | Nối chuỗi chỉ tốn 3 chân ESP32 để điều khiển **8 LED** (4 ngăn) và **4 chân chọn kênh MUX** |
| **CD74HC4067** (`mux`) | IC ghép kênh 16 ngõ vào (Multiplexer) | Gom 12 tín hiệu (`4 công tắc cửa` + `4 siêu âm ECHO` + `4 cân HX711 DT`) về **1 chân** trên ESP32 |
| **8x LED Xanh (`OK`) / Đỏ (`BUSY`)** | Đèn báo trạng thái từng ngăn | Báo ngăn trống, đang mở chốt, có đồ hay bị lỗi cảm biến |
| **4x Servo Motor** (`servo1`–`servo4`) | Chốt khóa điện tử | Quay `90°` = Mở chốt cửa; quay `0°` = Khóa chốt cửa |
| **4x Slide Switch** (`sw1`–`sw4`) | Công tắc cảm biến đóng/mở cửa | Gạt sang trái (`3V3`) = Cửa **MỞ**; gạt sang phải (`GND`) = Cửa **ĐÓNG** |
| **4x HC-SR04** (`sr1`–`sr4`) | Cảm biến siêu âm (đo khoảng cách) | Kiểm tra vật cản trong ngăn (ngưỡng có đồ: `<= 20 cm`) |
| **4x HX711 (5kg)** (`hx1`–`hx4`) | Cảm biến cân trọng lượng | Cân vật nặng đặt trong ngăn (ngưỡng có đồ: `>= 0.05 kg`) |

---

## 2. Cách đưa lên Wokwi để chạy thử

1. Mở [wokwi.com](https://wokwi.com) → chọn **New Project** → **ESP32**.
2. Copy nội dung từ 2 file trong thư mục `campushub-locker-sim/` dán vào 2 tab tương ứng trên Wokwi:
   * [sketch.ino](file:///c:/personal/nhúng/campushub-locker-sim/sketch.ino) → tab `sketch.ino`
   * [diagram.json](file:///c:/personal/nhúng/campushub-locker-sim/diagram.json) → tab `diagram.json`
3. Vào tab **Library Manager** → bấm dấu **`+`** → tìm và chọn cài miễn phí 4 thư viện *(không bấm `UPLOAD A LIBRARY`)*:
   * `HX711 Arduino Library` (hoặc `HX711`)
   * `LiquidCrystal I2C`
   * `Keypad`
   * `ESP32Servo`
4. Giữ cả 4 thanh trượt **HX711 (Cảm biến cân)** ở **`0 kg`** rồi bấm nút **Play (màu xanh lá)** để ESP32 trừ bì (`tare()`) chính xác.

---

## 3. Tính năng thông minh ở phiên bản v2 (4 ngăn)

* **Tự động phân bổ ngăn trống:** Khi gửi đồ (`A`) hoặc trả đồ thuê (`C`), bạn không cần chọn ngăn thủ công — hệ thống tự tìm ngăn trống đầu tiên, bật chốt và **nhấp nháy LED Xanh** ở ngăn đó để dẫn hướng.
* **Bộ đếm ngược an toàn 60 giây (Pha 1):** Khi chốt đang mở, LCD đếm ngược từ `60s`. Nếu quá thời gian chưa đóng cửa hoàn tất, hệ thống tự hú còi và khóa lại an toàn.
* **Chế độ chẩn đoán nhanh (`[D]`):** Ở màn hình chờ, bấm **`D`** để ESP32 quét tuần tự cả 4 ngăn, hiển thị tình trạng cửa, cân nặng và khoảng cách siêu âm lên LCD & Serial.
* **Kiểm tra chéo 2 cảm biến (Pha 2):** Khi đóng cửa, bắt buộc **cả cân HX711 và siêu âm HC-SR04** đều khớp trạng thái mới chốt giao dịch.

---

## 4. Kịch bản thực hành nhanh

Khi vừa bấm Play:
* **Ngăn 1 & Ngăn 3:** Đang **TRỐNG** (LED Xanh sáng).
* **Ngăn 2 & Ngăn 4:** Đang **CÓ ĐỒ** (LED Đỏ sáng) — PIN nhận đồ: Ngăn 2 = **`654321`**, Ngăn 4 = **`888888`**.
* **Mã đơn Gửi đồ (`[A]`):** `111111`, `222222`, `333333`, `444444`.
* **Mã đơn Trả đồ thuê (`[C]`):** `555555`, `777777`.

### Thử nghiệm Gửi đồ (`A`) hoặc Trả đồ thuê (`C`):
1. Bấm **`A`** (hoặc **`C`**) → nhập **`111111`** (hoặc **`555555`**) → bấm **`#`**.
2. Hệ thống tự chọn **Ngăn 1** (ngăn trống đầu tiên), mở chốt Servo (`90°`) và **nháy LED Xanh Ngăn 1**.
3. Gạt **Slide Switch Ngăn 1 (`sw1` - Công tắc cửa)** sang trái (`3V3`) để **Mở cửa**.
4. Kéo **HX711 (`hx1` - Cảm biến cân)** lên `>= 0.05 kg` (ví dụ `1.0 kg`) **VÀ** kéo **HC-SR04 (`sr1` - Cảm biến siêu âm)** xuống `<= 20 cm` (ví dụ `10 cm`).
5. Gạt **`sw1`** về phải (`GND`) để **Đóng cửa** → Servo khóa (`0°`), **LED Đỏ Ngăn 1 sáng**, LCD hiện **PIN nhận đồ 6 số mới**.

### Thử nghiệm Nhận đồ (`B`):
*(Trước khi đóng cửa, nhớ kéo `hx2`/`sr2` giả lập trong ngăn đang có hàng rồi mới kéo về `0 kg` & `> 20 cm`).*
1. Bấm **`B`** → nhập **`654321`** (Ngăn 2) hoặc **`888888`** (Ngăn 4) → bấm **`#`**.
2. Gạt công tắc mở cửa, đưa **HX711** về `0 kg` và **HC-SR04** ra `> 20 cm`, rồi gạt công tắc đóng cửa → Servo khóa, **LED Xanh sáng**.
