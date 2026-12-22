# SMC3 firmware 1.11 (December 2026)

Load `SMC3.ino` with the Arduino IDE (board: Arduino Uno). Pins, serial commands and the saved settings are the same as in 1.00, so the wiring, SimTools and the SMC3 Utility need no changes. The Utility shows **Arduino SMC3 ver 1.11** when the new firmware is running.

## 1.11: fixes after the first test on the rig

Version 1.10 vibrated and made more noise on the real rig.

* **Vibration near Clip Input:** the new early braking reacted to pot noise and kicked the motor with PWMrev while it was only holding. The speed is now averaged, slow movements are ignored and the braking power builds up gradually.
* **Buzz while holding and moving slowly:** PWMmin now fades in over the first 6 positions from the target instead of switching on and off.
* **Jump when another motor is selected in the Utility (Manual mode):** each motor now has its own soft start.
* **Blocked lever check:** uses the averaged position, so pot noise cannot hide a blocked motor.

## What changed compared with 1.00

| Topic | 1.00 | 1.11 |
| :--- | :--- | :--- |
| **Start** | Jumped to the game position at full PWMmax | Blends from the rest position into the game over 4 s |
| **Data stops** | Held the last position for ever | Returns slowly to the rest position after 10 s without data |
| **Clip Input** | Braked only after passing it | Brakes before reaching it |
| **Kd on motor 2** | Never worked (always zero) | Works, same code for all motors |
| **Max Limits or broken pot wire** | Stopped one motor and released it | Stops all motors and brakes them |
| **Blocked lever or slipping pot** | Kept pushing at full power | Safety stop after 0.3 s at full power without movement |
| **Motor on again after a stop** | Jumped to the game position | Soft start |
| **Reversals** | Full opposite power at once | Brakes first, then builds up over a few ms |
| **Program hangs** | Motors kept their last power | Watchdog restarts the Arduino, then soft start |
| **Overheated IBT_2** | Reset pulse too short (about 1 µs) | 20 µs (the BTS7960 needs 3 µs) |
| **PID speed** | About 3000 per second | About 3300 per second |

Removed because this rig does not use them: MODE1 bridges, second serial port, REVERSE_MOTOR1 and the A5 motion scaling pot. Motor 3 is off unless `ENABLE_MOTOR3` is uncommented.

## Good to know

* **Switch the 24V on before starting SimTools or the game.** If the game sends data while the motors have no power, the firmware sees "full power, no movement" and makes a safety stop.
* **After a safety stop the "L" LED on the Arduino is on.** Find the cause, then press reset, or press ON for the motors in the SMC3 Utility.
* The rest position is measured at every power up or reset.
* While the SMC3 Utility is open the rig does not park, because the Utility sends data all the time.
* The times and safety values are at the top of `SMC3.ino`.

## First test on the rig

Nobody on the rig, and a hand on the 24V switch.

1. 24V off: load the firmware, open the SMC3 Utility, check **ver 1.11** and that all settings are still there.
2. Move each lever by hand: the green line must follow. Press reset.
3. Disconnect the rods. 24V on: the levers must hold still.
4. Move the slider in the Utility: the first movement of each motor takes 4 s, the next ones are immediate. Hold near the orange line: no kicks or vibration.
5. Close the Utility: after 10 s the levers return slowly to the rest position.
6. Connect the rods and repeat steps 3 to 5, then run a game with a low SimTools intensity.
7. Check Max Limits on your frame (README, section XI.9).

## How it was tested

The compiled firmware ran in an ATmega328P emulator, together with a simple model of the motors, the load, keyway play, friction, pot noise and the frame stops. 1.10 was tested with too little pot noise, which is why the vibration was missed. The model is only approximate: use the numbers to compare versions. The first test of 1.11 on the real rig, on 22 December 2026, felt good: the vibration of 1.10 was gone. A run in Le Mans Ultimate the same evening also went well, with Ki set to 2.

| Test | 1.00 | 1.10 | 1.11 |
| :--- | :--- | :--- | :--- |
| Shake while holding near Clip Input (thousandths of a degree) | 2 | 117 | under 1 |
| Shake while moving slowly | 18 | 22 | 16 |
| Buzz in the motor current, average | 0.9 A | 1.7 A | 0.5 A |
| Settings, commands, saved bytes, Max Limits and Clip Input positions | reference | identical | identical |
| Tracking error, 0.5 to 12 Hz | reference | same | same within 0.2° |
| Highest speed during start | 240 to 474°/s | 11 to 44°/s | 10 to 41°/s |
| Fastest hit on the frame, random full-range jumps, 11 rig variations | 393 to 545°/s | - | 65 to 228°/s |
| Blocked lever or stuck pot | keeps pushing | stops after 0.3 s | stops after 0.3 s |
| Unwanted safety stops | - | 0 | 0 |
| Timer rollover, serial garbage, forced hang | - | passed | passed |
