# Hướng Dẫn Mô Phỏng Smart Locker CampusHub — Bản 5 Tủ (v3 trên Wokwi)

Tài liệu này hướng dẫn chi tiết cách thiết lập, vận hành và kiểm thử mô hình phần cứng **tủ đồ thông minh 5 ngăn (v3)** trên trình giả lập **Wokwi** (chạy độc lập, chưa cần kết nối Backend/WiFi).

---

## 1. Điểm cải tiến của bản 5 tủ (v3)

1. **Hiển thị chính xác số cân `HX711`:**
   * Nối trực tiếp chân `DT` của cả 5 cảm biến cân `HX711` vào 5 chân riêng trên ESP32 (`GPIO 34, 35, 36/VP, 39/VN, 13`) thay vì đi qua IC ghép kênh `CD74HC4067`.
   * Dùng `wait_ready_timeout(250)` trước khi đọc cân để đảm bảo khi dùng chung xung nhịp `SCK` (`GPIO 5`), cảm biến luôn hoàn tất chu kỳ chuyển đổi 100ms trước khi trả về khối lượng.
2. **Thao tác giả lập đơn giản, trực quan:**
   * Lược bỏ cảm biến siêu âm `HC-SR04`, chỉ dùng **công tắc cửa (`Slide Switch`)** và **cân trọng lượng (`HX711`)** để tránh phải chỉnh nhiều linh kiện cùng lúc.
   * **Gửi đồ (`[A]`) & Trả đồ (`[C]`):** Không cần nhớ mã đơn 6 số — chỉ cần bấm **`1–5`** để chọn thẳng ngăn muốn test, hoặc bấm **`0`** để hệ thống tự chọn ngăn trống đầu tiên.
   * **Nhận đồ (`[B]`):** Rút gọn còn **mã PIN 4 số** dễ nhớ (`2222` cho Ngăn 2, `4444` cho Ngăn 4).

---

## 2. Thành phần linh kiện & Sơ đồ chân

### 2.1. Khối điều khiển trung tâm & giao tiếp
| Linh kiện trên Wokwi | ID trong `diagram.json` | Kết nối ESP32 / IC mở rộng | Vai trò |
| :--- | :--- | :--- | :--- |
| **ESP32 DevKit C V4** | `esp` | — | Vi điều khiển trung tâm |
| **LCD 20x4 I2C** | `lcd` | `SDA` → `21`, `SCL` → `22` | Hiển thị trạng thái 5 ngăn, hướng dẫn thao tác, số cân, đếm ngược 60s |
| **Keypad 4x4** | `keypad` | Hàng `R1..R4` → `sr_ctrl:Q2..Q5`; Cột `C1..C4` → `25, 33, 32, 23` | Nhập lựa chọn ngăn, mã PIN 4 số, lệnh `A/B/C/D/#/*` |
| **Buzzer** | `buzzer` | Chân `+` → `15`, `-` → `GND` | Phát âm báo thao tác thành công / cảnh báo lỗi |

### 2.2. Khối IC mở rộng (tiết kiệm chân ESP32)
| IC mở rộng | ID | Kết nối ESP32 | Chức năng |
| :--- | :--- | :--- | :--- |
| **74HC595 (Tầng 1)** | `sr_led` | `DS` → `2`, `SHCP` → `12`, `STCP` → `0` | Điều khiển **8 LED** của Ngăn 1–4 (`Q0..Q7`) |
| **74HC595 (Tầng 2)** | `sr_ctrl` | `DS` ← `sr_led:Q7S`, `SHCP` → `12`, `STCP` → `0` | Điều khiển **2 LED** của Ngăn 5 (`Q0..Q1`) + **4 hàng Keypad** (`Q2..Q5`) |
| **74HC165** | `sr_sw` | `PL` → `14`, `CP` → `27`, `Q7` → `26`, `CE` → `GND` | Đọc trạng thái **5 công tắc cửa** (`D0..D4`) chỉ bằng 3 chân ESP32 |

### 2.3. Cụm linh kiện của 5 ngăn tủ
Mỗi ngăn gồm **1 Servo** (chốt khóa), **1 Slide Switch** (cảm biến đóng/mở cửa), **1 HX711** (cân trọng lượng `5kg`), **2 LED** (`OK` xanh / `BUSY` đỏ + điện trở `220Ω`):

| Ngăn | Servo (`PWM`) | Công tắc cửa (`74HC165`) | Cân HX711 (`DT` / `SCK`) | LED Xanh (`OK`) / Đỏ (`BUSY`) | Trạng thái mặc định |
| :---: | :---: | :---: | :---: | :---: | :--- |
| **Ngăn 1** | `GPIO 18` | `sr_sw:D0` | `GPIO 34` / `GPIO 5` | `sr_led:Q0` / `Q1` | **TRỐNG (`O`)** |
| **Ngăn 2** | `GPIO 19` | `sr_sw:D1` | `GPIO 35` / `GPIO 5` | `sr_led:Q2` / `Q3` | **CÓ ĐỒ (`X`)** — PIN: `2222` |
| **Ngăn 3** | `GPIO 17` | `sr_sw:D2` | `GPIO 36 (VP)` / `GPIO 5` | `sr_led:Q4` / `Q5` | **TRỐNG (`O`)** |
| **Ngăn 4** | `GPIO 4` | `sr_sw:D3` | `GPIO 39 (VN)` / `GPIO 5` | `sr_led:Q6` / `Q7` | **CÓ ĐỒ (`X`)** — PIN: `4444` |
| **Ngăn 5** | `GPIO 16` | `sr_sw:D4` | `GPIO 13` / `GPIO 5` | `sr_ctrl:Q0` / `Q1` | **TRỐNG (`O`)** |

---

## 3. Cài đặt và khởi chạy trên Wokwi

1. Truy cập [wokwi.com](https://wokwi.com) → chọn **New Project** → **ESP32**.
2. Dán nội dung từ các file trong repo vào Wokwi:
   * Tab `sketch.ino` ← file `sketch.ino`
   * Tab `diagram.json` ← file `diagram.json`
3. Mở tab **Library Manager** → bấm **`+`** → cài đúng **3 thư viện** sau:
   * `HX711 Arduino Library` *(hoặc `HX711`)*
   * `LiquidCrystal I2C`
   * `ESP32Servo`
4. **Trước khi bấm Play:** Đảm bảo 5 công tắc `sw1..sw5` đang ở bên phải (`GND` = Đóng) và 5 thanh trượt `hx1..hx5` ở mức `0 kg` để ESP32 trừ bì (`tare()`) chính xác khi khởi động.
5. Bấm nút **Play** (màu xanh lá). Khi khởi động xong, màn hình LCD 20x4 sẽ hiển thị:
   ```text
   CAMPUSHUB LOCKER v3
   1:O 2:X 3:O 4:X 5:O
   [A]Gui [B]Nhan [C]Tra
   [D] Kiem tra 5 ngan
   ```
   *(Trong đó `O` = Ngăn trống / LED Xanh sáng; `X` = Ngăn có đồ / LED Đỏ sáng).*

---

## 4. Sơ đồ luồng hoạt động hiện tại (`sketch.ino` v3)

```mermaid
flowchart TD
    A["STATE_IDLE: Chờ lệnh"] --> B{"Nhận phím"}
    B -->|"[A] / [C]"| C["STATE_CHOOSE_SLOT: Chọn 1-5 hoặc 0"]
    B -->|"[B]"| D["STATE_INPUT_PIN: Nhập PIN 4 số + #"]
    B -->|"[D]"| E["Quét kiểm tra 5 ngăn (1.5s/ngăn)"]
    E --> A

    C -->|"Ngăn trống hợp lệ"| F["Pha 1: unlockCompartment (90°) + Đếm 60s"]
    D -->|"Khớp pickupPin"| F
    D -->|"Sai PIN"| D

    F --> G{"STATE_DOOR_OPEN"}
    G -->|"Bấm * hoặc Hết 60s"| H["abortSession(): Khóa Servo (0°), giữ nguyên trạng thái ngăn"]
    H --> A

    G -->|"doorWasOpened = true và Cửa ĐÓNG"| I{"Kiểm tra readWeightKg()"}
    I -->|"Gửi/Trả: W >= 0.05 kg"| J["Khóa Servo + occupied=true + Sinh PIN 4 số"]
    I -->|"Nhận: W < 0.05 kg"| K["Khóa Servo + occupied=false + Xóa PIN"]
    I -->|"Không đạt điều kiện cân"| L["Buzzer báo lỗi + Nháy LED Đỏ + Chờ mở/đóng lại"]
    L --> G
    J --> A
    K --> A
```

---

## 5. Kịch bản thực hành chi tiết

### Kịch bản 1: Gửi đồ (`[A]`) hoặc Trả đồ thuê (`[C]`)
1. **Chọn chế độ:** Trên Keypad bấm **`A`** (Gửi đồ) hoặc **`C`** (Trả đồ).
2. **Chọn ngăn:**
   * Bấm **`0`** (hoặc **`#`**) để hệ thống **tự chọn ngăn trống đầu tiên** (ví dụ Ngăn 1).
   * Hoặc bấm trực tiếp **`1`**, **`3`**, **`5`** để mở đúng ngăn trống mong muốn.
   * *Kết quả Pha 1:* Servo ngăn đó quay `90°` (mở chốt), LED Xanh nhấp nháy, LCD bắt đầu đếm ngược `60s`.
3. **Thao tác bỏ đồ (Pha 2):**
   * Click vào **Slide Switch** (`sw`) của ngăn đang mở để gạt sang trái (`3V3` = **Cửa MỞ**).
   * Click vào **HX711** (`hx`) của ngăn đó, kéo thanh trượt **Pressure** lên mức bất kỳ `>= 0.1 kg` (ví dụ `2 kg` hoặc `5 kg`). Quan sát LCD dòng 3 hiển thị **`Can nang: 5.00 kg`**.
   * Click lại vào **Slide Switch** (`sw`) gạt sang phải (`GND` = **Cửa ĐÓNG**).
4. **Hoàn tất:**
   * Servo quay về `0°` (khóa chốt), LED chuyển từ Xanh sang **Đỏ**, còi kêu bíp đôi.
   * LCD và Serial Monitor in ra **mã PIN 4 số mới** của ngăn đó (ví dụ `PIN nhan: 5831`). Bấm phím bất kỳ để quay về màn hình chính.

---

### Kịch bản 2: Nhận đồ (`[B]`)
1. Trên Keypad bấm **`B`**.
2. Nhập **mã PIN 4 số** + **`#`**:
   * Dùng **`2222`** để mở **Ngăn 2**, hoặc **`4444`** để mở **Ngăn 4** (hoặc mã PIN vừa tạo ở Kịch bản 1).
   * *Kết quả Pha 1:* Servo quay `90°`, LED Xanh nhấp nháy, LCD đếm ngược `60s`.
3. **Thao tác lấy đồ (Pha 2):**
   * Gạt **Slide Switch** sang trái (**Cửa MỞ**).
   * Kéo thanh trượt **HX711** của ngăn đó về **`0 kg`** (mô phỏng đã lấy hết đồ). Quan sát LCD báo **`Can nang: 0.00 kg`**.
   * Gạt **Slide Switch** sang phải (**Cửa ĐÓNG**).
4. **Hoàn tất:** Servo khóa về `0°`, LED chuyển sang **Xanh**, trạng thái trên LCD đổi từ `X` thành `O`.

---

### Kịch bản 3: Chẩn đoán nhanh 5 ngăn (`[D]`)
1. Ở màn hình chính, bấm **`D`**.
2. Hệ thống tự động quét lần lượt từ **Ngăn 1 đến Ngăn 5** (mỗi ngăn 1,5 giây), hiển thị trạng thái (`TRONG`/`CO DO`), **`Can nang: x.xx kg`** và trạng thái cửa (`DANG MO`/`DA DONG`) lên cả LCD và Serial Monitor.

---

### Kịch bản 4: Kiểm thử lỗi & An toàn (Edge Cases)
* **Đóng cửa khi chưa đặt đồ (khi Gửi/Trả):** Nếu gạt `sw` đóng lại mà cân vẫn `0.00 kg`, còi báo lỗi, LED Đỏ nhấp nháy cảnh báo, LCD hiện `LOI: Can = 0.00 kg!` và chốt vẫn giữ mở để bạn đặt lại đồ.
* **Đóng cửa khi chưa lấy hết đồ (khi Nhận):** Nếu gạt `sw` đóng lại mà cân vẫn `>= 0.05 kg`, LCD báo `LOI: Hay lay het do!`.
* **Hủy phiên chủ động:** Bất kỳ lúc nào đang mở cửa, bấm **`*`** để hủy phiên và khóa chốt ngay lập tức.
* **Timeout 60 giây:** Nếu quá `60s` không đóng cửa, hệ thống tự hú còi báo và khóa chốt an toàn.

---

## 6. Xử lý sự cố thường gặp

| Hiện tượng | Nguyên nhân | Cách khắc phục |
| :--- | :--- | :--- |
| **Cân luôn hiện `0.00 kg`** | Thanh trượt `HX711` đã bị kéo sẵn `> 0 kg` trước khi bấm Play | Đưa toàn bộ 5 thanh trượt `hx1..hx5` về `0 kg` rồi bấm nút Reset trên Wokwi để `tare()` lại |
| **Keypad bấm không ăn** | Nhấn phím quá nhanh hoặc đang trong lúc `delayDiagnostic` | Giữ click chuột trên phím khoảng `0.1s`, không bấm khi đang chạy chế độ `[D]` |
| **Không báo lỗi khi chưa mở cửa** | Quên gạt công tắc `sw` sang trái trước khi gạt lại sang phải | Đảm bảo gạt `sw` sang trái (`DANG MO`) ít nhất 0.5s để LCD cập nhật trạng thái mở cửa trước khi đóng lại |
