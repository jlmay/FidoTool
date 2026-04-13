import os, sys, threading, time, hid
import tkinter as tk
from tkinter import ttk, scrolledtext, messagebox

# ========== HID 管理类 ==========
class HIDManager:
    # 设备过滤前缀：仅显示 GOODIX FIDO Dongle 设备
    DEVICE_FILTER_PREFIX = "GOODIX FiDo Dongle"

    def __init__(self):
        self.device = None

    def list_devices(self):
        # 获取所有HID设备
        devices = hid.enumerate()

        # 过滤设备：仅保留包含指定字符串的设备
        filtered_devices = [
            d for d in devices
            if self.DEVICE_FILTER_PREFIX in d.get('product_string', '')
        ]

        # 构建返回数据结构
        return [{
            'vendor_id': d['vendor_id'],
            'product_id': d['product_id'],
            'path': d['path'],
            'manufacturer': d.get('manufacturer_string', ''),
            'product': d.get('product_string', '')
        } for d in filtered_devices]

    def open_device(self, vid, pid):
        self.device = hid.device()
        self.device.open(vid, pid)
        self.device.set_nonblocking(True)

    def close(self):
        if self.device:
            try:
                self.device.close()
            except Exception:
                pass
        self.device = None

    def write(self, data: bytes):
        if not self.device:
            raise RuntimeError("设备未连接")
        self.device.write(data)

    def read(self, size=64):
        if not self.device:
            return None
        return self.device.read(size)


# ========== 主程序界面 ==========
class HIDApp:
    def __init__(self, root):
        self.root = root
        self.root.title("HID 通信工具 (Fido 验证使用)")
        self.root.geometry("600x350")

        self.hid_mgr = HIDManager()
        self.connected = False
        self.device_info = []
        self.stop_read = threading.Event()

        # 自定义命令配置 (按钮名, 要发送的数据)
        self.custom_cmds = [
            ("SELECT1", "FF FF FF FF C0 00 05 00 A4 04 00 00 10 00 10 19 00 02"),
            ("SELECT", "FF FF FF FF C0 00 15 00 A4 04 00 10 A0 00 00 48 44 47 53 4E 31 31 10 00 10 19 00 02"),

        ]

        self.create_widgets()
        self.refresh_devices()

    # ---------------- widgets ----------------
    def create_widgets(self):
        button_width = 15
        self.device_combo = ttk.Combobox(self.root)
        self.refresh_btn = ttk.Button(self.root, text="刷新设备", command=self.refresh_devices, width=button_width)
        self.connect_btn = ttk.Button(self.root, text="连接", command=self.toggle_connection, width=button_width)
        self.data_entry = ttk.Entry(self.root)
        self.send_btn = ttk.Button(self.root, text="发送", command=self.send_data, width=button_width)
        self.log_area = scrolledtext.ScrolledText(self.root, state='disabled')

        # ---- 行列布局 ----
        self.device_combo.grid(row=0, column=0, columnspan=4, padx=(8, 2), pady=5, sticky="we")
        self.refresh_btn.grid(row=0, column=4, padx=(2, 8), pady=5, sticky="e")

        # === 第二行: 连接 + 3个命令 + 清日志 ===
        self.connect_btn.grid(row=1, column=0, padx=(8, 2), pady=5, sticky="we")

        # 自定义命令按钮
        self.custom_btns = []
        for i, (name, _) in enumerate(self.custom_cmds, start=1):
            btn = ttk.Button(self.root, text=name, command=lambda n=name: self.send_custom(n), width=button_width)
            btn.grid(row=1, column=i, padx=2, pady=5, sticky="we")
            self.custom_btns.append(btn)

        # 清除日志
        self.clear_btn = ttk.Button(self.root, text="清除日志", command=self.clear_log, width=button_width)
        self.clear_btn.grid(row=1, column=len(self.custom_cmds) + 1, padx=(2, 8), pady=5, sticky="we")

        # 第三行：输入 + 发送
        self.data_entry.grid(row=2, column=0, columnspan=4, padx=(8, 2), pady=5, sticky="we")
        self.send_btn.grid(row=2, column=4, padx=(2, 8), pady=5, sticky="e")

        # 日志框
        self.log_area.grid(row=3, column=0, columnspan=5, padx=8, pady=(5, 8), sticky="nsew")

        # 列权重
        for i in range(3):
            self.root.grid_columnconfigure(i, weight=1)
        self.root.grid_columnconfigure(3, weight=1)
        self.root.grid_rowconfigure(3, weight=1)

    # ---------------- 功能 ----------------
    def log(self, msg):
        t = time.strftime("%H:%M:%S")
        self.log_area.configure(state='normal')
        self.log_area.insert(tk.END, f"[{t}] {msg}\n")
        self.log_area.configure(state='disabled')
        self.log_area.see(tk.END)

    def clear_log(self):
        self.log_area.configure(state='normal')
        self.log_area.delete("1.0", tk.END)
        self.log_area.configure(state='disabled')

    def refresh_devices(self):
        devices = self.hid_mgr.list_devices()
        self.device_info = devices
        self.device_combo['values'] = [
            f"{d['product']} (VID={d['vendor_id']:04X}, PID={d['product_id']:04X})" for d in devices
        ]
        if devices:
            self.device_combo.current(0)
        self.log(f"检测到 {len(devices)} 个设备")

    # ---------- 连接/断开切换 ----------
    def toggle_connection(self):
        if self.connected:
            self.disconnect_device()
        else:
            idx = self.device_combo.current()
            if idx < 0 or idx >= len(self.device_info):
                messagebox.showwarning("提示", "未选择设备")
                return
            d = self.device_info[idx]
            try:
                self.hid_mgr.open_device(d["vendor_id"], d["product_id"])
                self.connected = True
                self.connect_btn.config(text="断开")
                self.log(f"已连接到 {d['product']}")
                self.stop_read.clear()
                threading.Thread(target=self.read_loop, daemon=True).start()
            except Exception as e:
                self.log(f"连接失败: {e}")

    def disconnect_device(self):
        self.connected = False
        self.stop_read.set()
        self.hid_mgr.close()
        self.connect_btn.config(text="连接")
        self.log("设备已断开")

    # ---------- 发送 ----------
    def send_data(self, cmd: str = None):
        if not self.connected:
            self.log("未连接设备")
            return
        text = cmd or self.data_entry.get().strip()
        if not text:
            return
        try:
            clean = text.replace(" ", "").replace(",", "")
            data = bytes.fromhex(clean)
            if len(data) < 64:
                data += bytes(64 - len(data))
            elif len(data) > 64:
                data = data[:64]
            report = bytes([0]) + data
            self.hid_mgr.write(report)
            self.log(f"发送 ({len(data)}B): {' '.join(f'{b:02X}' for b in data)}")
        except Exception as e:
            self.log(f"发送失败: {e}")

    def send_custom(self, name):
        for n, cmd in self.custom_cmds:
            if n == name:
                self.send_data(cmd)
                break

    # ---------- 接收 ----------
    def read_loop(self):
        while not self.stop_read.is_set():
            try:
                data = self.hid_mgr.read(64)
                if data:
                    data_bytes = bytes(data)
                    hex_str = " ".join(f"{x:02X}" for x in data_bytes)
                    self.log(f"接收 ({len(data_bytes)}B): {hex_str}")
            except OSError:
                self.log("设备断开连接")
                self.disconnect_device()
                break
            except Exception as e:
                self.log(f"读取错误: {e}")
                break
            time.sleep(0.05)

# --------- 主程序入口 --------------
def main():
    # Windows: 以管理员权限运行
    if os.name == "nt":
        try:
            import ctypes
            if not ctypes.windll.shell32.IsUserAnAdmin():
                params = " ".join(sys.argv)
                ctypes.windll.shell32.ShellExecuteW(None, "runas", sys.executable, params, None, 1)
                sys.exit(0)
        except Exception:
            pass

    root = tk.Tk()
    HIDApp(root)
    root.mainloop()

if __name__ == "__main__":
    main()