# How to put new code on the CH32

The Lomenett has two brains:

- **The big brain (RP).** It runs the screen and buttons.
- **The little brain (CH32).** It turns the power on and off.

You can't plug the little brain into your computer. So we teach the big
brain to be a messenger for a while. Then we give it its normal job back.

**What you need:**

- `picorvd.uf2` (in this folder). This turns the big brain into the messenger.
- `lomenett_ch32_power.elf`. This is the new code for the little brain.
- `lomenett.ino.uf2`. This is the big brain's normal job.

---

## Step 1: Make the new code (skip if you already have the .elf)

```
cp -r ch32_supervisor ~/Arduino/ch32fun/projects/lomenett_ch32_power
cd ~/Arduino/ch32fun/projects/lomenett_ch32_power
make lomenett_ch32_power.elf
```

Now you have `lomenett_ch32_power.elf`. 🎉

## Step 2: Hold the power on

Bridge **RT_EN** with a wire or tweezers. This keeps the big brain awake
while we work on the little brain.

## Step 3: Turn the big brain into the messenger

1. Plug the Lomenett into the computer.
2. Put it in bootloader mode. Run this:
   ```
   stty -F /dev/ttyACM0 1200
   ```
   (Or hold the BOOTSEL button while you plug it in.)
3. A USB drive shows up. Drag `picorvd.uf2` onto it.
4. The drive goes away by itself. That's good!

## Step 4: Send the new code to the little brain

```
gdb lomenett_ch32_power.elf
```

Then type these one at a time:

```
target extended-remote /dev/ttyACM0
load
monitor reset
quit
```

When gdb asks a yes/no question, type `y`.

## Step 5: Give the big brain its normal job back

1. Put it in bootloader mode again (same as Step 3).
2. Drag `lomenett.ino.uf2` onto the USB drive.

All done! 🎉

---

## If it doesn't work

- **gdb can't connect?** The little brain might be asleep. Keep RT_EN
  bridged and try again. Or hold the button while you power it on.
- **No `/dev/ttyACM0`?** Run `ls /dev/ttyACM*` and use the name it shows.
- **gdb says "MIS-MATCHED"?** Ignore it. That message is wrong.

---

*`picorvd.uf2` is built from picorvd2, a fork of
[aappleby/picorvd](https://github.com/aappleby/picorvd) by Austin Appleby
(MIT license, see LICENSE). It was built for the RP2350 with SWIO on GP17.*
