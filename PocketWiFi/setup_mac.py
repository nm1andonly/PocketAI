"""One-time USB setup for the M5 CoreS3 Lite. Uses the Python standard library."""
import getpass
import glob
import os
import select
import sys
import termios
import time
import tty


def wait_reply(fd, seconds):
    deadline = time.monotonic() + seconds
    buf = b""
    while time.monotonic() < deadline:
        ready, _, _ = select.select([fd], [], [], max(0, deadline-time.monotonic()))
        if not ready:
            break
        part = os.read(fd, 1024)
        if not part:
            raise OSError("USB отключён")
        buf += part
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            if line.startswith(b"M5SETUP "):
                return line.strip()
        if len(buf)>2048:
            buf = b""
    return b""


def send(fd, message):
    while message:
        n = os.write(fd, message[:64])
        if n <= 0:
            raise OSError("Ошибка записи в USB")
        message = message[n:]
        if message:
            time.sleep(0.02)


def configure(fd):
    for _ in range(6):
        send(fd, b"\nM5SETUP?\n")
        if wait_reply(fd, 1) == b"M5SETUP READY 1":
            break
    else:
        sys.exit("Плата не ответила. Загрузи PocketWiFi.ino и открой на M5 экран с паролем Wi-Fi.")
    print("M5 подключена. Введи данные домашней сети 2,4 ГГц.")
    print("При вводе пароля и ключа символы скрыты. После каждого ввода нажимай Enter.")
    ssid = input("Название сети Wi-Fi: ")
    password = getpass.getpass("Пароль Wi-Fi: ")
    key = getpass.getpass("Ключ OpenAI API (sk-…): ").strip()
    fields = [x.encode("utf-8") for x in (ssid, password, key)]
    if any(any(ch in f for ch in (b"\0", b"\t", b"\r", b"\n")) for f in fields):
        sys.exit("В данных обнаружен перенос строки или табуляция. Повтори ввод.")
    if not 1 <= len(fields[0]) <= 32 or (password and not 8 <= len(fields[1]) <= 64):
        sys.exit("Проверь длину названия сети и пароля.")
    if not key.startswith("sk-") or not 20 <= len(fields[2]) <= 512:
        sys.exit("Проверь ключ. Он должен начинаться с sk-.")
    send(fd, b"M5SETUP?\n")
    if wait_reply(fd, 4) != b"M5SETUP READY 1":
        sys.exit("Время настройки истекло. Открой настройку на M5 и запусти ещё раз.")
    send(fd, b"M5SAVE\t" + b"\t".join(fields) + b"\n")
    result = wait_reply(fd, 6)
    if result == b"M5SETUP 200":
        print("Данные сохранены на M5. Дождись кнопки ASK и задай вопрос.")
    elif result == b"M5SETUP 400":
        sys.exit("Проверь данные Wi-Fi и ключ.")
    else:
        sys.exit("Подтверждение не получено. Посмотри на экран M5.")


def main():
    if not sys.stdin.isatty():
        sys.exit("Запусти этот файл в Терминале.")
    ports = sorted(glob.glob("/dev/cu.usbmodem*"))
    if not ports:
        sys.exit("Подключи M5 кабелем для данных и закрой Serial Monitor.")
    if len(ports)>1:
        print(*ports, sep="\n")
        port = input("Введи полный путь порта M5 из Arduino IDE: ")
        if port not in ports:
            sys.exit("Такого порта нет в списке.")
    else:
        port = ports[0]
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
    try:
        original = termios.tcgetattr(fd)
        try:
            tty.setraw(fd)
            settings = termios.tcgetattr(fd)
            settings[4] = settings[5] = termios.B115200
            termios.tcsetattr(fd, termios.TCSANOW, settings)
            termios.tcflush(fd, termios.TCIFLUSH)
            configure(fd)
        finally:
            termios.tcsetattr(fd, termios.TCSANOW, original)
    finally:
        os.close(fd)


if __name__ == "__main__":
    try:
        main()
    except (KeyboardInterrupt, EOFError):
        sys.exit("\nОтменено.")
    except (OSError, termios.error):
        sys.exit("Ошибка USB. Закрой Arduino IDE и старый мост, проверь кабель и повтори.")

