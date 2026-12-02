#include <Arduino.h>
#include "ESP32Encoder.h"
#include <U8g2lib.h>
#include "TMCStepper.h"
#include "OneButton.h"

// =====================================================================
// PIN Definitions
// =====================================================================
#define stEnPin 5    // Stepper Enable (LOW = enabled)
#define stDirPin 8   // Stepper Direction (direction is set via UART / shaft())
                     // NOTE: GPIO6..11 are SPI-flash pins on ESP32-WROOM modules.
#define stStepPin 15 // Stepper Step
#define encSwPin 34  // Encoder Switch PIN
#define encAPin 36   // Encoder PhaseA PIN
#define encBPin 39   // Encoder PhaseB PIN
#define powerPin 1   // NOTE: GPIO1 is UART0 TX (Serial) - re-checked by Serial.begin()

// =====================================================================
// OLED
// =====================================================================
U8G2_SH1106_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);

// =====================================================================
// Stepper driver (TMC2209 via UART)
// =====================================================================
#define SERIAL_PORT Serial2 // HardwareSerial port to TMC2209
#define DRIVER_ADDRESS 0b00 // TMC2209 address according to MS1 and MS2
#define R_SENSE 0.11f
TMC2209Stepper driver(&SERIAL_PORT, R_SENSE, DRIVER_ADDRESS);

// The driver UART is used from both cores (motion task + status polling)
SemaphoreHandle_t driverMutex;

// =====================================================================
// Encoder / Button
// =====================================================================
ESP32Encoder encoder;
OneButton pushButton(encSwPin, true);

// =====================================================================
// Valve definitions
// =====================================================================
struct Valve
{
  const char *name;
  uint16_t runCurrent;      // phase current [mA RMS]
  float holdCurrentFactor;  // hold current = factor * runCurrent
  uint16_t steps;           // full steps for 0..100 % opening
  uint16_t stepsPerSec;     // full step rate
  uint16_t closeOverdrive;  // extra steps when driving into the closed end stop
};

// Emerson EX4..EX8: values as used before (500 full steps/s).
//
// Danfoss ETS 25 (e.g. 034G4221), data sheet values:
//   bipolar permanent magnet stepper, 2-phase full step
//   phase resistance 52 Ohm +-10 %, phase inductance 85 mH
//   phase current 100 mA RMS (141 mA peak), supply 12 V DC
//   2625 steps full stroke (tolerance +160 / -0)
//   chopper drive 0..300 full steps/s, 300 recommended
//   -> overdrive of 160 steps when closing covers the stroke tolerance
const Valve valves[] = {
    //  name     run mA  hold  steps  steps/s  overdrive
    {"EX4-6",    500,   0.2f,  750,   500,     10},
    {"EX7",      750,   0.3f,  1600,  500,     10},
    {"EX8",      800,   0.6f,  2600,  500,     10},
    {"ETS25",    100,   0.5f,  2625,  300,     160},
};
const int valveCount = sizeof(valves) / sizeof(valves[0]);

Valve EXV; // selected valve

// =====================================================================
// State shared between UI (core 1) and motion task (core 0)
// =====================================================================
volatile int32_t actStpCount = 0;    // actual position [steps]
volatile int32_t targetStpCount = 0; // requested position [steps]
volatile bool homeRequest = false;   // drive to closed end stop and reset position
volatile bool moving = false;
volatile bool driverFault = false;   // over temperature -> driver disabled

TaskHandle_t motionTaskHnd;

// UI state
bool startup = true;
bool sel = false;
int item = 0;
int selPercCount = 0; // selected opening [%]
int64_t encCount_last = 0;

const char *textOL = "---", *textSHph = "---", *textSHgnd = "---", *textOT = " ";

// Status polling timer
const uint32_t statusInterval = 500000; // [us]
uint32_t statusLast = 0;

// =====================================================================
// Helpers
// =====================================================================
uint32_t halfPeriodUs()
{
  return 500000UL / EXV.stepsPerSec;
}

void stepPulse(uint32_t halfPeriod)
{
  digitalWrite(stStepPin, HIGH);
  delayMicroseconds(halfPeriod);
  digitalWrite(stStepPin, LOW);
  delayMicroseconds(halfPeriod);
}

void setDirection(bool open)
{
  xSemaphoreTake(driverMutex, portMAX_DELAY);
  driver.shaft(open);
  xSemaphoreGive(driverMutex);
  delayMicroseconds(20); // let the direction settle before the next step
}

// Returns encoder movement as -1 / 0 / +1 (one count per change)
int readEncoder()
{
  int64_t c = encoder.getCount();
  int dir = 0;
  if (c > encCount_last)
    dir = 1;
  else if (c < encCount_last)
    dir = -1;
  encCount_last = c;
  return dir;
}

void showMessage(const char *msg)
{
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x10_mr);
  u8g2.setCursor(10, 20);
  u8g2.print(msg);
  u8g2.sendBuffer();
}

// =====================================================================
// Motion task (core 0)
// =====================================================================
void motionTask(void *parameter)
{
  disableCore0WDT(); // the step loop busy-waits

  for (;;)
  {
    if (driverFault)
    {
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }

    if (homeRequest)
    {
      moving = true;
      Serial.println("Referencing: closing valve...");
      setDirection(false);
      uint32_t hp = halfPeriodUs();
      for (int i = EXV.steps + EXV.closeOverdrive; i > 0 && !driverFault; i--)
        stepPulse(hp);
      actStpCount = 0;
      targetStpCount = 0;
      homeRequest = false;
      moving = false;
      continue;
    }

    if (targetStpCount != actStpCount)
    {
      moving = true;
      bool open = targetStpCount > actStpCount;
      Serial.println(open ? "Open Valve..." : "Close Valve...");
      setDirection(open);
      uint32_t hp = halfPeriodUs();

      // Target may change while moving; stop when reached, on direction
      // change (handled in the next iteration) or on a new home request.
      while (!homeRequest && !driverFault)
      {
        int32_t t = targetStpCount;
        if (t == actStpCount || (t > actStpCount) != open)
          break;
        stepPulse(hp);
        actStpCount += open ? 1 : -1;
      }
      moving = false;
      continue;
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// =====================================================================
// Button callbacks
// =====================================================================
void Click()
{
  if (startup)
    sel = true;
  else
    targetStpCount = (int32_t)EXV.steps * selPercCount / 100;
}

void DoubleClick()
{
  if (startup)
    return;

  Serial.println("***********");
  Serial.printf("Valve        = %s\n", EXV.name);
  Serial.printf("selPercCount = %d\n", selPercCount);
  Serial.printf("targetSteps  = %d\n", (int)targetStpCount);
  Serial.printf("actStpCount  = %d\n", (int)actStpCount);

  xSemaphoreTake(driverMutex, portMAX_DELAY);
  Serial.printf("RMS current  = %u mA (cs=%u, ihold=%u)\n",
                driver.rms_current(), driver.irun(), driver.ihold());
  Serial.print("CHOPCONF: ");
  Serial.println(driver.CHOPCONF(), BIN);
  Serial.print("DRV_STATUS: ");
  Serial.println(driver.DRV_STATUS(), BIN);
  xSemaphoreGive(driverMutex);
  Serial.println("***********");
}

void LongPressStart()
{
  if (startup)
    return;
  // Re-reference: close fully (incl. overdrive) and reset position.
  selPercCount = 0;
  homeRequest = true;
}

// =====================================================================
// Driver status
// =====================================================================
const char *phaseText(bool a, bool b)
{
  if (a && b)
    return "A&B";
  if (a)
    return "A";
  if (b)
    return "B";
  return "---";
}

void pollDriverStatus()
{
  xSemaphoreTake(driverMutex, portMAX_DELAY);
  uint32_t status = driver.DRV_STATUS();
  xSemaphoreGive(driverMutex);

  textOL = phaseText(bitRead(status, 6), bitRead(status, 7));
  textSHgnd = phaseText(bitRead(status, 2), bitRead(status, 3));
  textSHph = phaseText(bitRead(status, 4), bitRead(status, 5));

  if (bitRead(status, 1)) // otpw: over temperature pre-warning
    textOT = "w";
  if (bitRead(status, 0)) // ot: over temperature -> disable
  {
    textOT = "!";
    driverFault = true;
    digitalWrite(stEnPin, HIGH);
  }
}

// =====================================================================
// SETUP
// =====================================================================
void setup()
{
  driverMutex = xSemaphoreCreateMutex();

  pinMode(stEnPin, OUTPUT);
  pinMode(stStepPin, OUTPUT);
  pinMode(stDirPin, OUTPUT);
  pinMode(powerPin, OUTPUT);
  digitalWrite(powerPin, LOW);
  digitalWrite(stStepPin, LOW);
  digitalWrite(stEnPin, LOW);

  // Encoder
  ESP32Encoder::useInternalWeakPullResistors = UP;
  encoder.attachSingleEdge(encAPin, encBPin);
  encoder.setFilter(1023);
  encoder.clearCount();
  encCount_last = 0;

  // Button
  pushButton.attachClick(Click);
  pushButton.attachDoubleClick(DoubleClick);
  pushButton.attachLongPressStart(LongPressStart);

  // Communication
  u8g2.begin();
  Serial.begin(115200);
  Serial2.begin(115200);

  // Driver: keep it off until the valve (and its current) is known
  driver.begin();
  driver.toff(0);               // driver disabled
  driver.microsteps(0);         // full step (MRES = 8), interpolated to 256 by MicroPlyer
  driver.intpol(true);
  driver.rms_current(100, 0.5); // safe minimum until a valve is selected
  driver.en_spreadCycle(false); // stealthChop
  driver.pwm_autoscale(true);   // needed for stealthChop

  // ---------------- Valve selection ----------------
  while (startup)
  {
    pushButton.tick();

    item = constrain(item + readEncoder(), 0, valveCount - 1);

    if (sel)
    {
      EXV = valves[item];
      startup = false;
    }

    u8g2.clearBuffer();
    u8g2.setFontMode(1);
    u8g2.setFont(u8g2_font_6x10_mr);
    u8g2.setCursor(0, 10);
    u8g2.print(F("Startup"));
    u8g2.setCursor(0, 20);
    u8g2.print(F("Select Valve"));
    u8g2.setCursor(0, 45);
    u8g2.setFont(u8g2_font_10x20_mr);
    u8g2.print(valves[item].name);
    u8g2.sendBuffer();
  }

  // ---------------- Configure driver for valve ----------------
  driver.rms_current(EXV.runCurrent, EXV.holdCurrentFactor);
  driver.iholddelay(10);  // smooth ramp down to hold current
  driver.TPOWERDOWN(20);  // ~0.4 s full current after the last step
  driver.toff(5);         // enable driver

  Serial.printf("Valve: %s\n", EXV.name);
  Serial.printf("Run current: %u mA (set: %u mA), hold factor: %.2f\n",
                EXV.runCurrent, driver.rms_current(), EXV.holdCurrentFactor);
  Serial.printf("Steps: %u, rate: %u steps/s, overdrive: %u\n",
                EXV.steps, EXV.stepsPerSec, EXV.closeOverdrive);

  // ---------------- Start motion task and reference ----------------
  xTaskCreatePinnedToCore(motionTask, "motion", 4096, NULL, 1, &motionTaskHnd, 0);

  homeRequest = true;
  showMessage("Close Valve...");
  while (homeRequest)
    delay(50);

  encoder.clearCount();
  encCount_last = 0;
  statusLast = micros();
}

// =====================================================================
// LOOP
// =====================================================================
void loop()
{
  pushButton.tick();

  // Selected opening: clamp at 0 / 100 % (no wrap-around for a valve)
  selPercCount = constrain(selPercCount + readEncoder(), 0, 100);

  int32_t act = actStpCount;
  int actPercCount = act * 100 / EXV.steps;

  // ---------------- Display ----------------
  u8g2.clearBuffer();
  u8g2.setFontMode(1);
  u8g2.setFont(u8g2_font_6x10_mr);
  int cH = u8g2.getMaxCharHeight();
  int cW = u8g2.getMaxCharWidth();

  if (homeRequest)
  {
    u8g2.setCursor(10, 20);
    u8g2.print(F("Close Valve..."));
    u8g2.sendBuffer();
    return;
  }

  // Row #1
  u8g2.setCursor(0, cH * 1 - 3);
  u8g2.print(EXV.name);
  u8g2.setCursor(cW * 8, cH * 1 - 3);
  u8g2.print(EXV.runCurrent);
  u8g2.print(F("mA "));
  u8g2.print(EXV.stepsPerSec);
  u8g2.print(F("/s"));
  // Row #2
  u8g2.setCursor(0, cH * 2 - 3);
  u8g2.print(F("Steps max:"));
  u8g2.setCursor(cW * 13, cH * 2 - 3);
  u8g2.print(EXV.steps);
  // Row #3
  u8g2.setCursor(0, cH * 3 - 3);
  u8g2.print(F("To go: "));
  u8g2.setCursor(cW * 8, cH * 3 - 3);
  u8g2.print(selPercCount);
  u8g2.setCursor(cW * 12, cH * 3 - 3);
  u8g2.print("%");
  if (moving)
  {
    u8g2.setCursor(cW * 15, cH * 3 - 3);
    u8g2.print(F("move"));
  }
  // Row #4
  u8g2.setCursor(0, cH * 4 - 3);
  u8g2.print(F("T| OL | SC PH | GND |"));
  // Row #5
  u8g2.setCursor(0, cH * 5 - 3);
  u8g2.print(textOT);
  u8g2.setCursor(cW * 3, cH * 5 - 3);
  u8g2.print(textOL);
  u8g2.setCursor(cW * 9, cH * 5 - 3);
  u8g2.print(textSHph);
  u8g2.setCursor(cW * 16, cH * 5 - 3);
  u8g2.print(textSHgnd);
  // Big Row
  u8g2.setCursor(cW * 9, 61);
  u8g2.print(act);
  u8g2.setCursor(cW * 14, 61);
  u8g2.print("steps");
  u8g2.setFont(u8g2_font_10x20_mr);
  u8g2.setCursor(0, 64);
  u8g2.print(actPercCount);
  u8g2.setCursor(35, 64);
  u8g2.print("%");

  u8g2.sendBuffer();

  // ---------------- Driver status ----------------
  if (micros() - statusLast >= statusInterval)
  {
    statusLast = micros();
    pollDriverStatus();
  }
}
