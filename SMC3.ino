//****************************************************************************************************************
//
//  SMC3 - 3DOF motor PID driver for motion simulators (Arduino UNO R3 + IBT-2 / BTS7960 H-bridges)
//
//  Version 1.11 - Luis Clement, 2DOF platform mover, 130 kg rig  (https://github.com/luisclement/DIY-2-DOF-Simulator)
//
//  Based on the original SMC3.ino by RufusDufus
//  (https://www.xsimulator.net/community/threads/smc3-arduino-3dof-motor-driver-and-windows-utilities.4957)
//
//  Same pins, same serial commands and same EEPROM layout as the previous 1.00 version, so the SMC3 Utility,
//  SimTools and the settings already saved in the Arduino keep working. The SMC3 Utility shows "ver 1.11" once
//  this version is loaded.
//
//  1.11, after the first test on the rig:
//   - No more vibration near Clip Input: the early braking reacted to pot noise.
//   - Quieter holding and slow movements: PWMmin fades in over the first few positions instead of switching on.
//   - Each motor has its own soft start, so choosing another motor in the SMC3 Utility no longer makes it jump.
//
//  What is different from 1.00:
//   - Kd now works on motor 2 (it was always zero before). All motors share the same code.
//   - Real soft start: from the rest position the rig blends into the game motion over SOFT_START_MS.
//   - Soft park: if the data stops for PARK_DELAY_MS the rig returns slowly to its rest position.
//   - Clip Input: the motors brake before reaching it, so a heavy rig no longer swings far past it.
//   - Safety stop: a motor past Max Limits, a broken pot wire or a blocked motor stops ALL motors and brakes them.
//   - Reversals: the opposite drive builds up over a few milliseconds instead of being applied at once.
//   - Watchdog: if the program ever hangs, the Arduino restarts and soft starts again.
//   - Pots are averaged over 4 readings, and the PID runs faster (about 3300 cycles per second instead of 3000).
//   - Saving settings no longer pauses motor control.
//
//****************************************************************************************************************

#include <EEPROM.h>
#include <avr/wdt.h>

//****************************************************************************************************************
//    Things you may want to change
//****************************************************************************************************************

// Pot scaling: these two raw analogue readings become 0 and 1023. This is the 1.8x magnification.
// If you change them, set Kp, Max Limits and Clip Input again.
#define POT_RAW_MIN        220
#define POT_RAW_MAX        790

#define SOFT_START_MS     4000UL   // time to blend from the rest position into the game motion
#define PARK_MS           4000UL   // time to return to the rest position
#define PARK_DELAY_MS    10000UL   // park after this long without any serial data

#define SLEW_STEP            8     // max increase of motor power per PID cycle (0-255). Reducing power is never delayed

#define FRICTION_RAMP        6     // PWMmin is reached at this distance from the target (0-1023 scale). Higher = softer

#define BRAKE_AHEAD          8     // brake if the lever would pass Clip Input within this many steps of 8 ms (0 = off)
#define BRAKE_MIN_MOVE      40     // ignore slower movements (in the same time), so pot noise cannot trigger it
#define BRAKE_GAIN          10     // braking power for each position past Clip Input, up to PWMrev

#define LIMIT_SAMPLES        4     // PID cycles outside Max Limits before the safety stop (4 = 1 ms, ignores pot noise)
#define STALL_MS           300     // safety stop if a motor gets full PWMmax for this long and does not move
#define STALL_MOVE          12     // smallest movement (0-1023 scale) that counts as moving
#define STALL_MIN_PWM      100     // the stall check is off below this power, so a low PWMmax can be used when testing

//#define ENABLE_MOTOR3            // uncomment only if a third motor AND its pot are connected

//****************************************************************************************************************
//    Commands (each one is '[' + 3 bytes + ']')
//
//    [Axx],[Bxx],[Cxx]     Position for motor 1,2,3 (0-1023)
//    [Dxx],[Exx],[Fxx]     Kp x100                      [Gxx],[Hxx],[Ixx]     Ki x100
//    [Jxx],[Kxx],[Lxx]     Kd x100                      [Mxx],[Nxx],[Oxx]     Ks (Kd is updated every Ks cycles)
//    [Pxy],[Qxy],[Rxy]     PWMmin (x), PWMmax (y)       [Sxy],[Txy],[Uxy]     Max Limits (x), Clip Input (y)
//    [Vxy],[Wxy],[Xxy]     Deadzone (x), PWMrev (y)     [Zx-]                 PID divider (1-10)
//    [~xy]                 PWM frequency in kHz: motors 1 and 2 (x), motor 3 (y)
//    [en1],[en2],[en3]     Enable one motor             [ena]                 Enable all motors
//    [mo1],[mo2],[mo3]     Monitor a motor              [mo0]                 Stop monitoring
//    [rdx]                 Read back value x            [sav]                 Save the settings to EEPROM
//    [ver]                 Read the firmware version
//
//    Max Limits and Clip Input are distances from both ends of the range: a HIGHER value means LESS travel.
//
//    Pins
//
//                    Motor 1    Motor 2    Motor 3
//    PWM               9          10         11        to IBT-2 PWM input
//    ENA               2          4          6         to the other IBT-2 PWM input (direction)
//    ENB               3          5          7         to IBT-2 R_EN and L_EN (both together)
//    Pot               A0         A1         A2
//
//    Pin 8 is a test signal that toggles every cycle. Do not connect anything to it.
//    The "L" LED on the Arduino is on after a safety stop.
//****************************************************************************************************************

#define SOFTWARE_VERSION   111          // divide by 100
#define EEPROM_MARKER      114          // same layout as version 1.00
#define EEPROM_SIZE        53
#define BAUD_RATE          500000

#define START_BYTE         '['
#define END_BYTE           ']'

#define PID_PERIOD_US      250          // up to 4000 PID cycles per second
#define SPEED_CYCLES       32           // measure the speed every 32 cycles (8 ms). Do not go above 32
#define MONITOR_CYCLES     80           // send monitor data every 80 cycles (20 ms)
#define DEBUG_PIN          8

#define MAX_POS            1023
#define POT_SAMPLES        4            // the scaling below expects exactly 4
#define POT_FAULT_LOW      (10 * POT_SAMPLES)      // raw readings this close to 0 V or 5 V mean a broken wire
#define POT_FAULT_HIGH     (1013 * POT_SAMPLES)
#define POT_OFFSET         (POT_RAW_MIN * POT_SAMPLES)
#define POT_SPAN           ((POT_RAW_MAX - POT_RAW_MIN) * POT_SAMPLES)

// Same result as map(raw, POT_RAW_MIN, POT_RAW_MAX, 0, 1023), but without a slow division on every reading
#define POT_FACTOR         (((unsigned long)MAX_POS * 262144UL + POT_SPAN - 1) / POT_SPAN)

#ifdef ENABLE_MOTOR3
#  define MOTORS_USED      3
#else
#  define MOTORS_USED      2
#endif

enum MotorState
{
    Hold,       // holding the rest position, waiting for position data
    SoftStart,  // blending from the rest position into the game motion
    Running,    // following the game
    Parking     // returning to the rest position
};

struct MotorData
{
    // settings (saved in EEPROM)
    int  cutoffMin, cutoffMax;      // Max Limits: safety stop beyond these positions
    int  clipMin, clipMax;          // Clip Input: the target never goes beyond these positions
    int  deadZone;
    int  kp, ki, kd;                // all x100
    int  ks;
    int  pwmMin, pwmMax, pwmRev;

    // live values
    int  feedback;                  // measured position (0-1023)
    int  target;                    // position asked by the game, after Clip Input
    int  setpoint;                  // position the motor follows now
    int  moveFrom;                  // where the current soft start or parking began
    int  home;                      // rest position, measured at power up
    int  drive;                     // power applied now: -255..255, above 0 = forward (feedback increases)
    bool disabled;

    // soft start and parking
    MotorState state;
    bool newPosition;               // position data arrived since the last cycle
    unsigned long moveStart;        // when the current soft start or parking began
    int  blend;                     // progress of that movement: 0 = start, 1024 = end

    // PID memory
    int  cumError;
    int  lastPosition;
    int  ksCount;
    long dTerm;

    // speed measurement, for braking before Clip Input
    int  speedSum;                  // sum of the positions in the current 8 ms block
    int  lastSum;                   // the same for the previous block
    byte speedCount;
    int  ahead;                     // expected movement during the next 65 ms (0 when slow)

    // safety checks
    bool potFault;
    byte outsideCount;
    int  stallDirection;
    int  stallPosition;
    unsigned int stallStart;
};

const byte PinPwm[3] = {  9, 10, 11 };
const byte PinEna[3] = {  2,  4,  6 };
const byte PinEnb[3] = {  3,  5,  7 };
const byte PinPot[3] = { A0, A1, A2 };

// EEPROM addresses, same as version 1.00                    motor 1, 2, 3
const byte AdrCutoff[3]   = {  1,  6, 31 };
const byte AdrClip[3]     = {  2,  7, 32 };
const byte AdrDeadZone[3] = {  5, 10, 35 };
const byte AdrKp[3]       = { 11, 17, 36 };   // two bytes each
const byte AdrKi[3]       = { 13, 19, 38 };
const byte AdrKd[3]       = { 15, 21, 40 };
const byte AdrKs[3]       = { 44, 46, 48 };
const byte AdrPwmMin[3]   = { 23, 24, 42 };
const byte AdrPwmMax[3]   = { 25, 26, 43 };
const byte AdrPwmRev[3]   = { 27, 28, 29 };
#define ADR_DIVIDER   50
#define ADR_FREQ1     51
#define ADR_FREQ2     52

MotorData Motor[3];

unsigned long LastPacket = 0;       // when the last valid command arrived

int  PidDivider = 1;
int  Timer1FreqKHz = 25;            // PWM frequency of motors 1 and 2
int  Timer2FreqKHz = 31;            // PWM frequency of motor 3
unsigned long PwmFactor = 0;        // converts 0-255 to timer 1 counts
bool NoData = false;                // no command for PARK_DELAY_MS

unsigned long LoopCount = 0;
unsigned long LastCount = 0;
byte MonitorMotor = 0;              // 0 = off, 1-3 = motor sent to the utility

byte SaveImage[EEPROM_SIZE];        // settings waiting to be written, one byte per cycle
byte SavePosition = EEPROM_SIZE;    // EEPROM_SIZE = nothing to write


//****************************************************************************************************************
//    PWM
//****************************************************************************************************************

void InitPwmTimer1(int FreqKHz)     // pins 9 and 10
{
    unsigned int Top = (F_CPU / 2) / (FreqKHz * 1000UL);

    TCCR1A = TCCR1A & 0b11111100;                 // mode 8: phase and frequency correct, top = ICR1
    TCCR1B = 0b00010001;                          // no prescaler
    ICR1 = Top;
    PwmFactor = ((unsigned long)Top * 256UL) / 255UL + 1;
}

void InitPwmTimer2(int FreqKHz)     // pin 11: 31 kHz or 3.9 kHz only
{
    TCCR2B = (TCCR2B & 0b11111000) | (FreqKHz >= 15 ? 0x01 : 0x02);
}

void SetPwmFrequencies(int Freq1, int Freq2)
{
    Timer1FreqKHz = constrain(Freq1, 1, 100);
    Timer2FreqKHz = constrain(Freq2, 1, 100);
    InitPwmTimer1(Timer1FreqKHz);
    InitPwmTimer2(Timer2FreqKHz);
}

void WritePwm(byte Index, int Value)
{
    if (Index == 2)
    {
        analogWrite(PinPwm[2], Value);
    }
    else if (Value <= 0)
    {
        digitalWrite(PinPwm[Index], LOW);         // also disconnects the timer from the pin
    }
    else if (Value >= 255)
    {
        digitalWrite(PinPwm[Index], HIGH);
    }
    else
    {
        unsigned int Counts = (Value * PwmFactor) >> 8;
        if (Index == 0)
        {
            OCR1A = Counts;
            TCCR1A |= _BV(COM1A1);
        }
        else
        {
            OCR1B = Counts;
            TCCR1A |= _BV(COM1B1);
        }
    }
}

// All motor pins are on port D: pin number = bit number

void PinHigh(byte Pin) { PORTD |= (1 << Pin); }
void PinLow(byte Pin)  { PORTD &= ~(1 << Pin); }

// Drive one motor. The IBT-2 stays enabled; the motor sees the difference between the ENA and PWM pins.
// 0 = brake: both sides of the motor are connected to ground.

void SetDrive(byte Index, int Drive)
{
    if (Drive > 0)
    {
        WritePwm(Index, 255 - Drive);             // with ENA high the motor is driven while PWM is low
        PinHigh(PinEna[Index]);
    }
    else
    {
        WritePwm(Index, -Drive);
        PinLow(PinEna[Index]);
    }
    Motor[Index].drive = Drive;
}

// Switch the IBT-2 on. The short off pulse clears a stored overheat shutdown (the BTS7960 needs at least 3 us).

void EnableBridge(byte Index)
{
    PinLow(PinEnb[Index]);
    delayMicroseconds(20);
    PinHigh(PinEnb[Index]);
}


//****************************************************************************************************************
//    Position feedback
//****************************************************************************************************************

void ReadFeedback(byte Index)
{
    MotorData &m = Motor[Index];
    int Sum = 0;

    for (byte i = 0; i < POT_SAMPLES; i++)
    {
        Sum += analogRead(PinPot[Index]);
    }

    m.potFault = (Sum < POT_FAULT_LOW || Sum > POT_FAULT_HIGH);

    Sum = constrain(Sum - POT_OFFSET, 0, POT_SPAN);
    m.feedback = (Sum * POT_FACTOR) >> 18;
}


//****************************************************************************************************************
//    Soft start and parking
//****************************************************************************************************************

// Begin a slow movement from wherever the motor is now

void StartMove(MotorData &m, MotorState NewState)
{
    m.moveFrom = m.feedback;
    m.setpoint = m.feedback;
    m.moveStart = millis();
    m.blend = 0;
    m.state = NewState;
}

// Progress of a slow movement, 0-1024. It starts and ends gently.

int CalcBlend(unsigned long Elapsed, unsigned long Duration)
{
    if (Elapsed >= Duration)
    {
        return 1024;
    }
    long p = Elapsed * 1024UL / Duration;
    return (((p * p) >> 10) * (3072 - 2 * p)) >> 10;
}

void UpdateState(MotorData &m)
{
    if (m.newPosition && (m.state == Hold || m.state == Parking))
    {
        StartMove(m, SoftStart);
    }
    else if (NoData && (m.state == SoftStart || m.state == Running))
    {
        StartMove(m, Parking);
    }
    m.newPosition = false;

    if (m.state == Running)
    {
        m.setpoint = m.target;
    }
    else if (m.state == SoftStart || m.state == Parking)
    {
        unsigned long Elapsed = millis() - m.moveStart;
        int End = (m.state == SoftStart) ? m.target : m.home;

        if ((LoopCount & 7) == 0)                 // every 2 ms is enough, and saves time
        {
            m.blend = CalcBlend(Elapsed, (m.state == SoftStart) ? SOFT_START_MS : PARK_MS);
        }
        m.setpoint = m.moveFrom + (((long)(End - m.moveFrom) * m.blend) >> 10);

        if (m.blend == 1024)
        {
            m.state = (m.state == SoftStart) ? Running : Hold;
        }
    }
}


//****************************************************************************************************************
//    Safety stop: all motors off and braked. A motor runs again only after an enable command ([ena], [en1]...)
//****************************************************************************************************************

void SafetyStop()
{
    for (byte i = 0; i < MOTORS_USED; i++)
    {
        SetDrive(i, 0);
        Motor[i].disabled = true;
    }
    digitalWrite(LED_BUILTIN, HIGH);
}

void EnableMotor(byte Index)
{
    if (Index >= MOTORS_USED)
    {
        return;
    }

    MotorData &m = Motor[Index];
    if (m.disabled)
    {
        // coming back after a safety stop: stay here and soft start, do not jump to the game position
        m.disabled = false;
        m.outsideCount = 0;
        m.stallDirection = 0;
        m.cumError = 0;
        for (byte i = 0; i < MOTORS_USED; i++)
        {
            StartMove(Motor[i], Hold);
        }
        digitalWrite(LED_BUILTIN, LOW);
    }
    EnableBridge(Index);
}

// Returns false if this motor must not be driven

bool MotorIsSafe(MotorData &m)
{
    // Outside Max Limits, or pot disconnected

    if (m.potFault || m.feedback > m.cutoffMax || m.feedback < m.cutoffMin)
    {
        if (++m.outsideCount >= LIMIT_SAMPLES)
        {
            return false;
        }
    }
    else
    {
        m.outsideCount = 0;
    }

    // Full power but no movement in that direction: blocked lever, slipping pot or reversed wiring

    int Direction = 0;
    if (abs(m.drive) >= STALL_MIN_PWM && abs(m.drive) >= m.pwmMax)
    {
        Direction = (m.drive > 0) ? 1 : -1;
    }

    unsigned int Now = millis();
    int Position = m.lastSum / SPEED_CYCLES;      // average over 8 ms, so pot noise does not look like movement
    int Progress = (Position - m.stallPosition) * Direction;
    if (Direction == 0 || Direction != m.stallDirection || Progress > STALL_MOVE)
    {
        m.stallDirection = Direction;
        m.stallPosition = Position;
        m.stallStart = Now;
    }
    else if (Now - m.stallStart > STALL_MS)
    {
        return false;
    }
    else if (Progress < 0)
    {
        m.stallPosition = Position;               // still slowing down after a reversal: measure from here
    }

    return true;
}


//****************************************************************************************************************
//    PID and motor output
//****************************************************************************************************************

int CalcPid(MotorData &m)
{
    int Error = m.setpoint - m.feedback;

    if (abs(Error) <= m.deadZone)
    {
        m.cumError = 0;
    }
    else
    {
        m.cumError = constrain(m.cumError + Error, -1024, 1024);
    }

    if (++m.ksCount >= m.ks)
    {
        m.dTerm = (long)m.kd * (m.feedback - m.lastPosition);
        m.lastPosition = m.feedback;
        m.ksCount = 0;
    }

    long Result = (long)m.kp * Error + (long)m.ki * m.cumError - m.dTerm;
    Result >>= (m.state == Hold && NoData) ? 9 : 7;              // /128, or /512 to hold with low power
    return constrain(Result, -255, 255);
}

// More power is added in steps of SLEW_STEP. Less power is applied at once, and a reversal goes through
// braking first, so the motor slows down before it is driven the other way.

int LimitSlew(int Last, int Wanted)
{
    if ((Last > 0 && Wanted < 0) || (Last < 0 && Wanted > 0))
    {
        Last = 0;
    }
    if (Wanted > 0)
    {
        return min(Wanted, Last + SLEW_STEP);
    }
    return max(Wanted, Last - SLEW_STEP);
}

// How far the lever will move during the next BRAKE_AHEAD x 8 ms if it keeps its present speed.
// A heavy rig cannot stop at once, so braking has to begin before Clip Input is reached.
// The speed comes from the average position in two 8 ms blocks, which removes the pot noise.

void UpdateLookAhead(MotorData &m)
{
    m.speedSum += m.feedback;
    if (++m.speedCount < SPEED_CYCLES)
    {
        return;
    }
    int Movement = (long)(m.speedSum - m.lastSum) * BRAKE_AHEAD / SPEED_CYCLES;
    m.ahead = (abs(Movement) >= BRAKE_MIN_MOVE) ? Movement : 0;
    m.lastSum = m.speedSum;
    m.speedSum = 0;
    m.speedCount = 0;
}

// How far the lever is past Clip Input, or will be shortly: above 0 = too high, below 0 = too low, 0 = fine

int PastClip(MotorData &m)
{
    if (m.state != Running || m.pwmRev == 0)
    {
        return 0;
    }
    int Highest = max(m.feedback, m.feedback + m.ahead);
    int Lowest = min(m.feedback, m.feedback + m.ahead);
    if (Highest > m.clipMax)
    {
        return Highest - m.clipMax;
    }
    if (Lowest < m.clipMin)
    {
        return Lowest - m.clipMin;
    }
    return 0;
}

void ControlMotor(byte Index)
{
    MotorData &m = Motor[Index];
    int Pid = CalcPid(m);

    if (m.disabled)
    {
        return;
    }
    if (!MotorIsSafe(m))
    {
        SafetyStop();
        return;
    }

    UpdateLookAhead(m);
    int Past = PastClip(m);
    int Distance = abs(m.setpoint - m.feedback);
    int Wanted = 0;                               // inside the deadzone: brake

    if (Past != 0)
    {
        int Push = min(m.pwmMin + min(abs(Past), 25) * BRAKE_GAIN, m.pwmRev);
        Wanted = (Past > 0) ? -Push : Push;       // push back, harder when further past
    }
    else if (Distance > m.deadZone)
    {
        // PWMmin overcomes friction. Close to the target it is reduced: switching it on and off makes the motor buzz.
        int Friction = (Distance < FRICTION_RAMP) ? m.pwmMin * Distance / FRICTION_RAMP : m.pwmMin;

        if (Pid >= 0)
        {
            Wanted = min(Pid + Friction, m.pwmMax);
        }
        else
        {
            Wanted = -min(Friction - Pid, m.pwmMax);
        }
    }

    SetDrive(Index, LimitSlew(m.drive, Wanted));
}


//****************************************************************************************************************
//    Settings in EEPROM
//****************************************************************************************************************

void SetLimits(MotorData &m, int Cutoff, int Clip)
{
    m.cutoffMin = Cutoff;
    m.cutoffMax = MAX_POS - Cutoff;
    m.clipMin = Clip;
    m.clipMax = MAX_POS - Clip;
}

void ImageWord(byte Address, int Value)
{
    SaveImage[Address] = highByte(Value);
    SaveImage[Address + 1] = lowByte(Value);
}

int ReadWord(byte Address)
{
    byte High = EEPROM.read(Address);
    byte Low = EEPROM.read(Address + 1);
    return word(High, Low);
}

// Take a copy of the settings now. WriteSettings() stores it one byte at a time, so the motors never wait for it.

void SaveSettings()
{
    for (byte i = 0; i < EEPROM_SIZE; i++)
    {
        SaveImage[i] = EEPROM.read(i);            // keeps the unused bytes as they are
    }

    SaveImage[0] = EEPROM_MARKER;
    for (byte i = 0; i < 3; i++)
    {
        MotorData &m = Motor[i];
        SaveImage[AdrCutoff[i]]   = m.cutoffMin;
        SaveImage[AdrClip[i]]     = m.clipMin;
        SaveImage[AdrDeadZone[i]] = m.deadZone;
        ImageWord(AdrKp[i], m.kp);
        ImageWord(AdrKi[i], m.ki);
        ImageWord(AdrKd[i], m.kd);
        ImageWord(AdrKs[i], m.ks);
        SaveImage[AdrPwmMin[i]]   = m.pwmMin;
        SaveImage[AdrPwmMax[i]]   = m.pwmMax;
        SaveImage[AdrPwmRev[i]]   = m.pwmRev;
    }
    SaveImage[ADR_DIVIDER] = PidDivider;
    SaveImage[ADR_FREQ1]   = Timer1FreqKHz;
    SaveImage[ADR_FREQ2]   = Timer2FreqKHz;
    SavePosition = 0;
}

void WriteSettings()
{
    if (SavePosition < EEPROM_SIZE && eeprom_is_ready())
    {
        EEPROM.update(SavePosition, SaveImage[SavePosition]);
        SavePosition++;
    }
}

// Used only on a new Arduino with nothing saved: the settings of this rig after the test of 22 Dec 2026

void DefaultSettings()
{
    for (byte i = 0; i < 3; i++)
    {
        MotorData &m = Motor[i];
        m.deadZone = 1;
        m.kp = 144;
        m.ki = 3;
        m.kd = 13;
        m.ks = 20;
        m.pwmMin = 20;
        m.pwmMax = 194;
        m.pwmRev = 164;
    }
    SetLimits(Motor[0], 166, 219);
    SetLimits(Motor[1], 144, 228);
    SetLimits(Motor[2], 166, 228);
}

void LoadSettings()
{
    if (EEPROM.read(0) != EEPROM_MARKER)
    {
        DefaultSettings();
        SaveSettings();
        return;
    }

    for (byte i = 0; i < 3; i++)
    {
        MotorData &m = Motor[i];
        SetLimits(m, EEPROM.read(AdrCutoff[i]), EEPROM.read(AdrClip[i]));
        m.deadZone = EEPROM.read(AdrDeadZone[i]);
        m.kp = ReadWord(AdrKp[i]);
        m.ki = ReadWord(AdrKi[i]);
        m.kd = ReadWord(AdrKd[i]);
        m.ks = ReadWord(AdrKs[i]);
        m.pwmMin = EEPROM.read(AdrPwmMin[i]);
        m.pwmMax = EEPROM.read(AdrPwmMax[i]);
        m.pwmRev = EEPROM.read(AdrPwmRev[i]);
    }
    PidDivider = constrain(EEPROM.read(ADR_DIVIDER), 1, 10);
    Timer1FreqKHz = EEPROM.read(ADR_FREQ1);
    Timer2FreqKHz = EEPROM.read(ADR_FREQ2);
}


//****************************************************************************************************************
//    Serial commands
//****************************************************************************************************************

void SendTwoValues(byte Id, byte v1, byte v2)
{
    byte Packet[5] = { START_BYTE, Id, v1, v2, END_BYTE };
    Serial.write(Packet, 5);
}

void SendValue(byte Id, int Value)
{
    SendTwoValues(Id, highByte(Value), lowByte(Value));
}

byte StatusByte()
{
    return PidDivider * 16 + Motor[0].disabled + Motor[1].disabled * 2 + Motor[2].disabled * 4;
}

void SendPosition(byte Index)       // the target shown is the one the motor follows, including soft start and parking
{
    SendTwoValues('A' + Index, Motor[Index].feedback / 4, Motor[Index].setpoint / 4);
}

void SendPower(byte Index)
{
    SendTwoValues('a' + Index, StatusByte(), abs(Motor[Index].drive));
}

int CyclesSinceLastRequest()
{
    unsigned long Delta = LoopCount - LastCount;
    if (LastCount == 0 || Delta > 32000)
    {
        Delta = 0;
    }
    LastCount = LoopCount;
    return Delta;
}

void SendResponse(byte Item)
{
    if (Item >= 'A' && Item <= 'X')
    {
        byte Index = (Item - 'A') % 3;
        MotorData &m = Motor[Index];

        switch ((Item - 'A') / 3)
        {
            case 0: SendPosition(Index);                          break;    // A B C
            case 1: SendValue(Item, m.kp);                        break;    // D E F
            case 2: SendValue(Item, m.ki);                        break;    // G H I
            case 3: SendValue(Item, m.kd);                        break;    // J K L
            case 4: SendValue(Item, m.ks);                        break;    // M N O
            case 5: SendTwoValues(Item, m.pwmMin, m.pwmMax);      break;    // P Q R
            case 6: SendTwoValues(Item, m.cutoffMin, m.clipMin);  break;    // S T U
            case 7: SendTwoValues(Item, m.deadZone, m.pwmRev);    break;    // V W X
        }
        return;
    }

    switch (Item)
    {
        case 'a':
        case 'b':
        case 'c': SendPower(Item - 'a');                                  break;
        case 'Y': SendTwoValues('Y', StatusByte(), 0);                    break;
        case 'Z': SendValue('Z', CyclesSinceLastRequest());               break;
        case '~': SendTwoValues('~', Timer1FreqKHz, Timer2FreqKHz);       break;
    }
}

void SetTarget(byte Index, int Position)
{
    MotorData &m = Motor[Index];
    m.target = constrain(Position, m.clipMin, m.clipMax);
    m.newPosition = true;
}

void ParseCommand(byte Cmd, byte v1, byte v2)
{
    int Value = word(v1, v2);

    LastPacket = millis();

    if (Cmd >= 'A' && Cmd <= 'X')
    {
        byte Index = (Cmd - 'A') % 3;
        MotorData &m = Motor[Index];

        switch ((Cmd - 'A') / 3)
        {
            case 0: SetTarget(Index, Value);            break;    // A B C
            case 1: m.kp = Value;                       break;    // D E F
            case 2: m.ki = Value;                       break;    // G H I
            case 3: m.kd = Value;                       break;    // J K L
            case 4: m.ks = Value;                       break;    // M N O
            case 5: m.pwmMin = v1; m.pwmMax = v2;       break;    // P Q R
            case 6: SetLimits(m, v1, v2);               break;    // S T U
            case 7: m.deadZone = v1; m.pwmRev = v2;     break;    // V W X
        }
        return;
    }

    switch (Cmd)
    {
        case 'Z':
            PidDivider = constrain(v1, 1, 10);
            break;

        case '~':
            SetPwmFrequencies(v1, v2);
            break;

        case 'm':
            if (v1 == 'o' && v2 >= '0' && v2 <= '3')
            {
                MonitorMotor = v2 - '0';
            }
            break;

        case 'r':
            if (v1 == 'd')
            {
                SendResponse(v2);
            }
            break;

        case 's':
            if (v1 == 'a' && v2 == 'v')
            {
                SaveSettings();
            }
            break;

        case 'v':
            if (v1 == 'e' && v2 == 'r')
            {
                SendValue('v', SOFTWARE_VERSION);
            }
            break;

        case 'e':
            if (v1 == 'n' && v2 == 'a')
            {
                for (byte i = 0; i < MOTORS_USED; i++)
                {
                    EnableMotor(i);
                }
            }
            else if (v1 == 'n' && v2 >= '1' && v2 <= '3')
            {
                EnableMotor(v2 - '1');
            }
            break;
    }
}

void CheckSerial()
{
    static byte Buffer[4];
    static byte Count = 0;
    static bool InPacket = false;

    while (Serial.available())
    {
        byte Received = Serial.read();

        if (!InPacket)
        {
            InPacket = (Received == START_BYTE);
            Count = 0;
        }
        else
        {
            Buffer[Count++] = Received;
            if (Count == 4)
            {
                InPacket = false;
                if (Received == END_BYTE)
                {
                    ParseCommand(Buffer[0], Buffer[1], Buffer[2]);
                }
            }
        }
    }
}


//****************************************************************************************************************
//    Setup
//****************************************************************************************************************

void setup()
{
    MCUSR = 0;                                    // needed to switch the watchdog off after a watchdog restart
    wdt_disable();

    LoadSettings();
    Serial.begin(BAUD_RATE);

    for (byte i = 0; i < 3; i++)
    {
        digitalWrite(PinEnb[i], LOW);             // bridges off
        digitalWrite(PinEna[i], LOW);
        digitalWrite(PinPwm[i], LOW);
        pinMode(PinEnb[i], OUTPUT);
        pinMode(PinEna[i], OUTPUT);
        pinMode(PinPwm[i], OUTPUT);
        Motor[i].disabled = true;
    }
    pinMode(DEBUG_PIN, OUTPUT);
    pinMode(LED_BUILTIN, OUTPUT);
    digitalWrite(LED_BUILTIN, LOW);

    SetPwmFrequencies(Timer1FreqKHz, Timer2FreqKHz);

    ADCSRA = (ADCSRA & 0b11111000) | 0b100;       // faster analogue readings: prescaler 16

    // The position at power up is the rest position: hold it, and come back to it when parking

    for (byte i = 0; i < 3; i++)
    {
        MotorData &m = Motor[i];
        ReadFeedback(i);                          // the first reading can be off, so it is not used
        ReadFeedback(i);
        m.home = m.target = m.setpoint = m.moveFrom = m.lastPosition = m.feedback;
        m.lastSum = m.feedback * SPEED_CYCLES;
    }

    LastPacket = millis();
    for (byte i = 0; i < MOTORS_USED; i++)
    {
        Motor[i].disabled = false;
        EnableBridge(i);
    }

    wdt_enable(WDTO_120MS);
}


//****************************************************************************************************************
//    Main loop
//****************************************************************************************************************

void loop()
{
    static unsigned long LastCycle = 0;
    static byte DividerCount = 0;
    static byte MonitorCount = 0;

    // Wait for the next cycle. Written this way it also works when micros() starts again from 0 every 71 minutes.

    while (micros() - LastCycle < PID_PERIOD_US) { ; }
    LastCycle += PID_PERIOD_US;
    if (micros() - LastCycle > 4 * PID_PERIOD_US)
    {
        LastCycle = micros();                     // too far behind: do not try to catch up
    }

    wdt_reset();
    PINB = _BV(0);                                // toggle pin 8 (DEBUG_PIN)

    if (++DividerCount >= PidDivider)
    {
        DividerCount = 0;
        NoData = (millis() - LastPacket > PARK_DELAY_MS);
        for (byte i = 0; i < MOTORS_USED; i++)
        {
            ReadFeedback(i);
            UpdateState(Motor[i]);
            ControlMotor(i);
        }
        LoopCount++;
    }

    CheckSerial();
    WriteSettings();

    if (++MonitorCount >= MONITOR_CYCLES)
    {
        MonitorCount = 0;
        if (MonitorMotor > 0)
        {
            SendPosition(MonitorMotor - 1);
            SendPower(MonitorMotor - 1);
        }
    }
}
