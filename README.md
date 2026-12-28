# Waveshare Bluetooth Snippet Keyboard

Turn a Waveshare ESP32-S3-Touch-LCD-7 (SKU 27078) into a Bluetooth LE keyboard.
Organize up to 80 buttons across four named pages on the 800x480 touchscreen.
Each page has five rows of four buttons. Tap a button to type its saved snippet.
Choose double-tap or long-press for a second snippet on each button.

## Switch pages

- Swipe left for the next page or right for the previous one. Pages wrap around.
- Tap the page number below the Bluetooth indicator to advance one page.
- Hold the page number to open the list of page names, then tap a name.

With one active page, the page number is hidden.

## Configure the buttons

1. Open the [macOS configurator](ESP32KeyboardConfigurator/README.md) or edit
   `snippets.txt` in a text editor.
2. Set **Active pages** (1-4), enter a **Page name** for each page and
   fill in the buttons. Inactive pages stay in the exported file.
3. Put `snippets.txt` in the root of a microSD card, insert it with the board
   powered off, then start the board.

For example, this file enables two pages:

```text
# Pages: 2
[PAGE 1]
# Name: Messages
"Hello";"Hello!";"Good morning!"
"Thanks";"Thank you.";"Thank you for your help."

[PAGE 2]
# Name: Notes
"Date";"Date: ";"Time: "
```

Keep the `#` in `# Pages:` and `# Name:`. Without `# Pages:`, all four
pages are active. Each `[PAGE n]` starts at the top left. Button lines
fill the grid from left to right, then down. Use `"";"";""` to skip a slot.
Each line gives the label, primary snippet and secondary snippet.
See the [color guide](THEME_COLORS_GUIDE.md) for styling options.

## Button groups

Hold a grouped button for 300 ms to show up to four choices. Lift your
finger, then tap a choice to send it. Tap outside the popup or use the
close button to cancel. A short tap still sends the primary snippet.
Groups replace the long-press action, but double taps still work in
Double-Tap mode.

Use **Hold for choices** in the configurator, or put each `# Group:` line
immediately below its parent button. For example, add this to a page:

```text
"Capture";"{mac:screenclip}";""
# Group: Screen to File|{mac:screen}
# Group: Area to File|{mac:area}
# Group: Screen to Clip|{mac:screenclip}
# Group: Area to Clip|{mac:clipboard}
```

This button sends native Mac screenshot shortcuts. A short tap copies
the full screen to the clipboard. Group choices do not take up grid slots.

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

Hold the Bluetooth indicator to turn off the backlight. Touch the screen
to wake it without typing. The default idle timeout is five minutes.

Snippets are stored as plain text and may appear in serial logs.
