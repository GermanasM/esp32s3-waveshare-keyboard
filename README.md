# Waveshare Bluetooth Snippet Keyboard

Turn a Waveshare ESP32-S3-Touch-LCD-7 (SKU 27078) into a Bluetooth LE keyboard.
Tap one of 20 buttons on the 800x480 touchscreen to type a saved snippet.
Choose double-tap or long-press for a second snippet on each button.

## Configure the buttons

1. Open the [macOS configurator](ESP32KeyboardConfigurator/README.md) or edit
   `snippets.txt` in a text editor.
2. Fill in the first page. The firmware displays five rows of four buttons.
3. Put `snippets.txt` in the root of a microSD card, insert it with the board
   powered off, then start the board.

A minimal file for the first two buttons looks like this:

```text
[PAGE 1]
"Hello";"Hello!";"Good morning!"
"Thanks";"Thank you.";"Thank you for your help."
```

Each row gives the button label, primary snippet and secondary snippet.
See the [color guide](THEME_COLORS_GUIDE.md) for styling options.

## Build and flash

Use ESP-IDF 5.2.2 or later. This project was tested with 5.2.2.
Set the board's serial selector to UART1 and connect its UART1 USB-C port
with a data cable. In an ESP-IDF shell, replace `PORT` with the serial port.

```sh
idf.py set-target esp32s3
idf.py -p PORT build flash
```

Run `set-target` only for initial setup because it regenerates `sdkconfig`.

## Pair and use

Select **ESP32 Keyboard 7in** or **ESP32 KB 7in** in your device's Bluetooth settings.
The indicator turns green when connected. Test a button in a blank document.

Snippets are stored as plain text and may appear in serial logs.
