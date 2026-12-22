# A handheld scope with a Raspberry Pi Zero 2 W

**The Zero 2 W is a good fit**: the best of the small boards for this. Test one
thing before you buy the other parts: its USB speed at 16 MSa/s (see below).

![How the parts connect, and what runs on the Pi](docs/pi-zero-build.svg)

## Why it fits

* **High-speed USB host (480 Mbit/s).** The ISDS205B sends each record while it
  records it: 2 MB/s at 1 MSa/s up to 32 MB/s at 16 MSa/s (two channels, one
  byte each), and it does not wait for a slow host. The ESP32-S3's 12 Mbit/s
  USB cannot carry that (see [ESP32.md](ESP32.md)); the Zero 2 W's can, on paper.
* **Linux and libusb.** The C core and the `isdsctl` tool build unchanged. They
  have no Mac-specific code; the one-line build below was checked with plain
  compiler flags.
* **Enough computer.** Four 1 GHz cores and 512 MB of RAM: plenty to find the
  trigger and keep the screen busy. A full 1M-sample record is 2 MB.
* **Pins to spare.** The screen needs 8 of the 40 header pins, which leaves
  room for four knobs and five buttons on the Pi itself.
* **Wi-Fi.** Later the same Pi could also show the scope on a phone.

## The one risk: USB speed at 16 MSa/s

The Zero 2 W's USB controller is the same simple type as on older Pis (DWC2).
It leans on the CPU and does not always reach the full USB 2.0 speed. A disk
test through the Zero 2 W's data port came "close to the limit of the USB bus"
([bret.dk](https://bret.dk/raspberry-pi-zero-2-w-benchmarks-comparison/)). But
a disk waits when the host falls behind, and the scope doesn't: it holds only
about 4 KB.

* **1, 4 and 8 MSa/s** (2–16 MB/s) should be safe.
* **16 MSa/s** (32 MB/s) needs the test below.
* **48 MSa/s** works on any host: its ~1020 samples come from the scope's own buffer.

If 16 MSa/s fails, the Pi version stays at 8 MSa/s and below, plus 48 MSa/s for
the fastest time bases. That is still a useful scope up to about 1 MHz.

## Screen: a 3.5″ IPS SPI screen (ST7796)

Get a **3.5″ IPS screen module with the ST7796 chip, 480×320 and 14 pins**.
These three are the same board, and the wiring below fits each of them:

| Shop | Choose | Price seen on 22 December 2026 |
|---|---|---|
| [AliExpress, Funkeydo Store](https://www.aliexpress.com/item/1005006112241357.html) | "3.5inch IPS no Touch" | €12.30 plus €6.77 delivery |
| [AliExpress, SZFYDOSH Technology Store](https://www.aliexpress.com/item/1005005815025499.html) | "No touch IPS" | €21.13 with delivery |
| [Amazon, Hosyond](https://www.amazon.com/dp/B0CMD7Y55M) | the 3.5″ IPS one with ST7796U; it has a touch layer, which you leave unconnected | see Amazon |

Before you pay, check that the listing says **ST7796** (U or S after it is
fine) and **IPS**, and that the pins are named VCC, GND, LCD_CS, LCD_RST,
LCD_RS, SDI(MOSI), SCK, LED and so on. The maker calls the board MSP3525, or
MSP3526 with touch, and
[its page](https://www.lcdwiki.com/3.5inch_IPS_SPI_Module_ST7796) has the pin
list and a size drawing.

* **It works with a Pi Zero.** Someone already runs a 4″ screen with this chip
  on a Raspberry Pi Zero W, with the same Linux driver and the same signal
  pins as below ([clrmsc/st7796-pi](https://github.com/clrmsc/st7796-pi)).
* **8 wires to the 40-pin header:** 5 V, ground, the backlight, and five
  signal lines (the SPI bus plus two control lines). That leaves enough pins
  for the four knobs and five buttons, so they connect straight to the Pi,
  with nothing in between.
* **IPS,** so it stays readable from an angle. 480×320 is enough for the
  10×8 grid, both traces and the readouts.
* **Up to about 15 pictures a second.** The Pi sends each picture over SPI,
  so it is not as smooth as an HDMI screen (60), but fine for a scope.
* **No touch needed:** the knobs and MENU do everything.
* **Linux already has the driver** (`panel-mipi-dbi`, in Raspberry Pi OS).
  Setup is a few lines in `config.txt` and a short list of start-up commands
  for the screen; see [Setting up](#setting-up-the-screen-knobs-and-buttons).

Get the **ST7796** kind. Look-alike modules with the ILI9488 chip need 3
bytes per pixel over SPI instead of 2, so they are about a third slower and
harder to set up. If you want a bigger picture, the **4.0″** ST7796 module
(also 480×320) is wired and set up the same way; LCDwiki's 4.0″ one isn't
IPS, so its colours shift more when seen from the side.

Why not the others:

* **HyperPixel 4.0:** a lovely 60 fps screen, but it takes every GPIO pin, so
  the knobs would need a Pico in between.
* **DSI screens** (like the official Raspberry Pi touch display): the Zero 2 W
  has no DSI connector.
* **Small HDMI screens** leave every pin free and run at 60 frames a second.
  But they need a mini-HDMI adapter and more power, cost about three times as
  much, and make the box bigger. Pick one if smoothness matters more than
  size: the knob and button wiring below stays the same.
* **No screen at all:** a phone over Wi-Fi, with the Pi serving a web page.
  That needs a web front end instead of the screen app.

## Knobs and buttons

![Front panel: the screen, four knobs and four buttons](docs/pi-zero-panel.svg)

Four knobs and four buttons do what you use all the time. MENU holds the
rest; in MENU, turn any knob to move and push it to choose.

| Knob | Turn | Push |
|---|---|---|
| VOLTS | volts/div of the selected channel | switch between CH1 and CH2 |
| POSITION | move that channel up or down | back to the middle |
| TIME | time/div; hold it down and turn to move the trace sideways | back to the middle |
| LEVEL | trigger level | level to 50 % |

| Button | What it does |
|---|---|
| AUTO | finds the signal: volts/div, position, trigger level and time/div |
| RUN/STOP | freezes the screen; the top bar shows RUN or STOP |
| SINGLE | catches one event, then stops; press again for the next one |
| MENU | trigger mode, edge, source and Force; per channel on/off, DC/AC and probe ×1/×10; save a screenshot and CSV; power off |
| POWER (optional) | shuts the Pi down safely. Press it again to start the Pi, as long as the power is still plugged in: it uses the Pi's built-in wake-up pin |

Turning VOLTS or POSITION switches that channel's Auto off, as in the Mac app.
Everything here exists in Scopelet today except one part of AUTO: it sets
volts/div, position and trigger level, but not yet time/div. Picking time/div
from the measured frequency is the one new piece of scope logic.

## Wiring

![Complete wiring: the screen, knobs and buttons on the Pi's 40-pin header](docs/pi-zero-wiring.svg)

**See the wiring in 3D:** open
[docs/pi-zero-wiring-3d.html](docs/pi-zero-wiring-3d.html) in a web browser
that is online (on GitHub, download the file first). Turn the model, click a
wire to see where it goes, and tick each wire off as you connect it.

Everything goes on the Pi's 40-pin header, with no extra boards. The numbers
are **header pin numbers** (1 to 40, as in the drawing), not GPIO numbers.
Pin 1 is the square pad at the microSD end of the header.

| Part | Its pin | Header pin | GPIO |
|---|---|---|---|
| Screen | VCC | 2 (5 V) | |
| Screen | GND | 20 | |
| Screen | LCD_CS | 24 | 8 |
| Screen | LCD_RST | 22 | 25 |
| Screen | LCD_RS (DC on other boards) | 18 | 24 |
| Screen | SDI(MOSI) | 19 | 10 |
| Screen | SCK | 23 | 11 |
| Screen | LED | 17 (3.3 V) | |
| Screen | SDO(MISO), the four CTP pins (touch), SD_CS | leave empty | |
| VOLTS knob | CLK, DT, SW | 11, 13, 15 | 17, 27, 22 |
| POSITION knob | CLK, DT, SW | 29, 31, 33 | 5, 6, 13 |
| TIME knob | CLK, DT, SW | 36, 38, 40 | 16, 20, 21 |
| LEVEL knob | CLK, DT, SW | 35, 37, 32 | 19, 26, 12 |
| Every knob | + | the 3.3 V strip | |
| Every knob | GND | the GND strip | |
| AUTO button | one leg | 7 | 4 |
| RUN/STOP button | one leg | 12 | 18 |
| SINGLE button | one leg | 16 | 23 |
| MENU button | one leg | 3 | 2 |
| POWER button (optional) | one leg | 5 | 3 |
| Every button | the diagonal leg | the GND strip | |
| 3.3 V strip | | 1 | |
| GND strip | | 9 | |

Leave pins 21 and 26 empty: the screen's SPI bus keeps them. Pins 27 and 28
are for the ID chip of add-on boards. Pins 8 and 10 (the serial port) stay
free for later.

* **Two strips on a small perfboard** save header pins (the header has only
  two 3.3 V pins). Feed one strip from pin 1 (3.3 V) and one from pin 9
  (GND). Every knob's + and GND, and the second leg of every button, go to
  the strips.
* **Knob modules** with five pins (CLK, DT, SW, +, GND; often sold as
  KY-040): + goes to the 3.3 V strip, **never to 5 V**. Their resistors would
  put the 5 V on the Pi's pins, which can damage them.
* **Bare encoders** (three legs on one side, two on the other): the middle
  one of the three goes to the GND strip, and the outer two to CLK and DT.
  The two switch legs go to SW and the GND strip. No resistors needed: the
  setup below turns on the Pi's own pull-ups.
* **PCB buttons** with four legs are two pairs joined inside. Use two legs
  that are diagonal from each other: one to the button's pin, the other to
  the GND strip.
* **A knob counts the wrong way?** Swap its CLK and DT wires.
* **The screen** runs from 5 V (pin 2), makes its own 3.3 V inside, and
  takes the Pi's 3.3 V signals. Its LED pin on 3.3 V keeps the backlight on.
* **Wires:** 40 in all, and 35 of them are female-to-female jumper wires. For
  those, solder a 2×20 header onto the Pi (or buy a Zero 2 WH), and pins onto
  the perfboard for the two strips and the buttons. The other 5 are short
  wires soldered on the perfboard, from each button to the GND strip.

## Setting up the screen, knobs and buttons

Do this once everything is wired. On the Pi, add these lines at the end of
`/boot/firmware/config.txt` (`sudo nano /boot/firmware/config.txt`), then
reboot. The numbers in these lines are GPIO numbers.

```
# Screen: 3.5" ST7796 on SPI0
dtparam=spi=on
dtoverlay=mipi-dbi-spi,spi0-0,speed=32000000
dtparam=compatible=st7796\0panel-mipi-dbi-spi
dtparam=width=480,height=320
dtparam=reset-gpio=25,dc-gpio=24
dtparam=write-only

# Knobs, turning: VOLTS, POSITION, TIME, LEVEL
dtoverlay=rotary-encoder,pin_a=17,pin_b=27,relative_axis=1,linux_axis=0
dtoverlay=rotary-encoder,pin_a=5,pin_b=6,relative_axis=1,linux_axis=1
dtoverlay=rotary-encoder,pin_a=16,pin_b=20,relative_axis=1,linux_axis=2
dtoverlay=rotary-encoder,pin_a=19,pin_b=26,relative_axis=1,linux_axis=3

# Knobs, pushing
dtoverlay=gpio-key,gpio=22,keycode=47,label=VOLTS
dtoverlay=gpio-key,gpio=13,keycode=25,label=POSITION
dtoverlay=gpio-key,gpio=21,keycode=20,label=TIME
dtoverlay=gpio-key,gpio=12,keycode=38,label=LEVEL

# Buttons
dtoverlay=gpio-key,gpio=4,keycode=30,label=AUTO
dtoverlay=gpio-key,gpio=18,keycode=19,label=RUNSTOP
dtoverlay=gpio-key,gpio=23,keycode=31,label=SINGLE
dtoverlay=gpio-key,gpio=2,keycode=50,label=MENU
dtoverlay=gpio-shutdown
```

**Test the knobs and buttons:**

```
sudo apt install -y evtest
sudo evtest
```

`evtest` lists one entry per knob and button. Type an entry's number, then
turn that knob or press that button: every click prints a line. Ctrl+C stops
it; run it again for the next one.

* A knob that steps only on every second click: add `steps-per-period=2` to
  its line.
* The POWER button: press it and the Pi shuts down; press it again and it
  starts.

**Give the screen its start-up commands.** These are the maker's own
([ST7796_Init.txt](https://www.lcdwiki.com/res/MSP3525_MSP3526/ST7796_Init.txt)),
rewritten for the Linux driver. Save them on the Pi as `st7796.txt`:

```
command 0x11          # wake up
delay 120
command 0x36 0x28     # landscape, 480 wide
command 0x3A 0x55     # 16-bit colour
command 0xF0 0xC3
command 0xF0 0x96
command 0xB4 0x02
command 0xB7 0xC6
command 0xC0 0xC0 0x00
command 0xC1 0x13
command 0xC2 0xA7
command 0xC5 0x21
command 0xE8 0x40 0x8A 0x1B 0x1B 0x23 0x0A 0xAC 0x33
command 0xE0 0xD2 0x05 0x08 0x06 0x05 0x02 0x2A 0x44 0x46 0x39 0x15 0x15 0x2D 0x32
command 0xE1 0x96 0x08 0x0C 0x09 0x09 0x25 0x2E 0x43 0x42 0x35 0x11 0x11 0x28 0x2E
command 0xF0 0x3C
command 0xF0 0x69
delay 120
command 0x21          # IPS screens need colour inversion
command 0x29          # screen on
```

Turn the list into `/lib/firmware/st7796.bin` with `mipi-dbi-cmd`, one small
Python file from
[notro/panel-mipi-dbi](https://github.com/notro/panel-mipi-dbi), then reboot:

```
wget https://raw.githubusercontent.com/notro/panel-mipi-dbi/main/mipi-dbi-cmd
python3 mipi-dbi-cmd st7796.bin st7796.txt
sudo cp st7796.bin /lib/firmware/
sudo reboot
```

**Test the screen.** After that reboot, the Pi's text console should show up
on the small screen. If the screen is only lit and stays blank, run
`cat /proc/fb`. It lists the screens Linux knows: `vc4drmfb` is the HDMI port,
and the name that starts with `panel-mipi` is the small one.

* **The small one is number 1:** the text goes to HDMI. Open
  `/boot/firmware/cmdline.txt` (`sudo nano /boot/firmware/cmdline.txt`), add a
  space and `fbcon=map:1` at the end of its one line, and reboot.
* **The small one is number 0:** check the wires, first LCD_RST and LCD_RS
  (pins 22 and 18), then SCK and SDI(MOSI) (pins 23 and 19).
* **It isn't in the list:** the driver didn't start. Check the screen lines in
  `config.txt`, and that `/lib/firmware/st7796.bin` is there.

If the picture looks wrong, change `st7796.txt`, then run the last three
commands above again:

* colours like a photo negative: delete the `0x21` line;
* red and blue swapped: `0x36 0x20` instead of `0x36 0x28`;
* upside down: `0x36 0xE8`.

Noise or garbage usually means the signal is too fast for the wires: use shorter ones,
or set `speed=16000000` in `config.txt`. If the picture is clean, try
`speed=48000000`, which makes it smoother.

## Parts

| Part | Notes |
|---|---|
| Raspberry Pi Zero 2 W | The quad-core Zero **2** W, not the older Zero W. |
| 2×20 pin header | Solder it on, or use a solderless "hammer header". The Zero 2 **WH** comes with one fitted. |
| 3.5″ IPS SPI screen: ST7796, 480×320, 14 pins | [Shop links above](#screen-a-35-ips-spi-screen-st7796). Not the ILI9488 kind. |
| micro-USB OTG adapter | micro-USB plug to USB-A socket, for the scope's own cable. It goes in the port marked **USB**, not PWR IN. If the computer end of your scope cable is USB-C, get a micro-USB to USB-C OTG adapter instead. |
| 5 V supply | The official Raspberry Pi micro-USB supply (5.1 V, 2.5 A), or a power bank with a 2.4 A port. |
| microSD card | 16–32 GB. |
| 4 rotary encoders and 4 PCB buttons | Five-pin knob modules (KY-040) and bare encoders both work. One more button if you want POWER. |
| Female-to-female jumper wires | 35, 10–20 cm long. They are usually sold as a strip of 40. |
| Small perfboard | For the two power strips and the buttons, with 15 pins cut from a 2.54 mm pin strip. |
| Case | A box or front panel that holds the screen, knobs and buttons. |

## Power

* **The scope asks for 500 mA** from the USB port. That's from its USB descriptor, read on the Mac.
* **The Zero passes its 5 V input straight to its USB port,** so the scope is powered through the Pi. Feed the Pi a good 5 V, 2.5 A supply.
* **The total is about 1–1.2 A at 5 V:** the Pi up to about 0.6 A, the screen about 0.1 A, and the scope up to 0.5 A. A 10,000 mAh power bank should run it for several hours.
* **The screen gets its 5 V from pin 2,** which is joined to the Pi's 5 V input. The knobs and buttons draw almost nothing.

## Software plan

1. **Install Raspberry Pi OS Lite (64-bit)** with Raspberry Pi Imager. Set Wi-Fi and SSH in the Imager, so you can log in from the Mac.
2. **Run the first test below.** It needs no screen.
3. **Wire the screen, knobs and buttons, and test them** ([setting up](#setting-up-the-screen-knobs-and-buttons)).
4. **Add the screen app.** It is written in C and draws straight to the screen, with no desktop. The knobs and buttons reach it as ordinary Linux input events. The trigger, record planner, channel Auto and readout logic are ported from [`ScopeEngine.swift`](app/Sources/ScopeApp/ScopeEngine.swift). It starts at power-on (systemd) and saves its settings to the SD card, so it comes back as you left it.
5. **New logic for the box:** AUTO also picks time/div, from the measured frequency. The same change can go into the Mac app.

On the Pi, the screen app should work on the samples as bytes and convert only
what it draws. The Mac app turns every sample into a `Double`, which is too
slow for a Zero.

## First test: is the Pi's USB fast enough?

The tool needs only the `core` and `cli` folders. Copy them from the Mac, in
this folder (put your Pi's user name and address in place of `<user>@<pi-address>`):

```
ssh <user>@<pi-address> mkdir -p isds-mac
scp -r core cli <user>@<pi-address>:isds-mac/
```

Then log in to the Pi (`ssh <user>@<pi-address>`) and run the rest there.

Install the compiler and libusb:

```
sudo apt install -y build-essential pkg-config libusb-1.0-0-dev
```

Build the command-line tool:

```
cd isds-mac
gcc -O2 -o isdsctl cli/isdsctl.c core/isds.c core/isds_usb.c core/isds_sim.c $(pkg-config --cflags --libs libusb-1.0) -lpthread -lm
```

Let your user open the scope without `sudo`:

```
echo 'SUBSYSTEM=="usb", ATTR{idVendor}=="d4a2", ATTR{idProduct}=="5661", MODE="0666"' | sudo tee /etc/udev/rules.d/60-isds.rules
sudo udevadm control --reload-rules && sudo udevadm trigger
```

Connect a 1 kHz square wave of about 2 V to CH2, leave CH1 open, and plug in
the scope. Then:

```
./isdsctl info
./isdsctl capture -r 16000000 -n 1048576 -s 2 -c 10
```

Each capture is 1,046,524 samples (65 ms) at 16 MSa/s.

**Good:** in all 10 captures CH2 shows `freq 1000 Hz` (or 1001), about 2 V
peak-to-peak, and CH1 stays near 0 V.

**The Pi is too slow if any of these happen:**
* the frequency reads 1040 Hz or more, or changes from capture to capture;
* CH1 suddenly shows the square wave (lost bytes swap the two channels);
* `capture failed`.

In that case, run the same capture with `-r 8000000`.
