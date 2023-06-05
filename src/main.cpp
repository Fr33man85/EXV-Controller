#include <Arduino.h>
#include "ESP32Encoder.h"
#include <U8g2lib.h>
#include "TMCStepper.h"
#include "OneButton.h"

TaskHandle_t  Core0TaskHnd ;  
TaskHandle_t  Core1TaskHnd ;


// PIN Definitions
//
#define stEnPin 5    // Stepper Enable
#define stDirPin 8   // Stepper Direction
#define stStepPin 15 // Stepper Step
#define encSwPin 34  // Encoder Switch PIN
#define encAPin 36   // Encoder PhaseA PIN
#define encBPin 39   // Encoder PhaseB PIN
#define powerPin 1

// OLED Settings
//
// Instantiate
U8G2_SH1106_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);

// Stepper Settings
//
#define SERIAL_PORT Serial2 // TMC2208/TMC2224 HardwareSerial port
#define DRIVER_ADDRESS 0b00 // TMC2209 Driver address according to MS1 and MS2
#define R_SENSE 0.11f
// Instantiate
TMC2209Stepper driver(&SERIAL_PORT, R_SENSE, DRIVER_ADDRESS);

// Encoder Settings
//
// Instantiate
ESP32Encoder encoder;

// Button Settings
//
// Instantiate
OneButton pushButton(encSwPin, true);

// Variable declerations
//
bool startup = true;
int encCount, encCount_last;
int selPercCount, // Percent selected
    selStpCount,  // Steps selected
    actPercCount, // Percent actual
    actStpCount,  // Steps actual
    diffCount;    // difference

uint32_t status;

bool statOLa,
    statOLb,
    statS2vsa,
    statS2vsb,
    statS2ga,
    statS2gb,
    statOT;


bool move = false;
bool next, prev, sel;
int item;
bool cycle = false;


String textValve, textOL, textSHph, textSHgnd, textOT;

// Timers
long int startMicros, stopMicros, durationMicros;
bool t0q, t1q, t2q, t3q;
long int timer0 = 10000;
long int timer1 = 4000;
long int timer2 = 2000;
long int timer3 = 1000;
long int timer0_last, timer1_last, timer2_last, timer3_last;

// Trigger
bool ptrig0, ptrig1 = false;

// Valve Settings
//
int pulsDelay = 1000;

struct valve
{
  int runCurrent;
  float holdCurrentFactor;
  int steps;
};
//  current  run, hold, steps
valve EX4 = {500, 0.2, 750};  // EX4..6
valve EX7 = {750, 0.3, 1600}; // EX7
valve EX8 = {800, 0.6, 2600}; // EX8
valve EXV;

//
// Functions
//
void Click()
{
  Serial.println("Click");

  if (startup)
  {
    sel = true;
  }
  else
  {
    move = true;
  }
}

void DoubleClick()
{
  Serial.println("DoubleClick");

  if (startup)
  {
  }
  else
  {
    Serial.println("***********");
    Serial.print("selPercCount = ");
    Serial.println(selPercCount);
    Serial.print("selStpCount = ");
    Serial.println(selStpCount);
    Serial.print("actPercCount = ");
    Serial.println(actPercCount);
    Serial.print("actStpCount = ");
    Serial.println(actStpCount);
    Serial.print("diffCount = ");
    Serial.println(diffCount);
    Serial.print("cur_a = ");
    Serial.println(driver.cur_a(), DEC);
    Serial.print("cur_b = ");
    Serial.println(driver.cur_b(), DEC);

    Serial.print("CHOPCONF: ");
    Serial.println(driver.CHOPCONF(), BIN);

    Serial.println("***********");
    Serial.print("DRV_STATUS: ");
    Serial.println(driver.DRV_STATUS(), BIN);
  }
}

void LongPressStart()
{
  Serial.println("LongPress");

  if (startup)
  {
  }
  else
  {

    // Display

    u8g2.setFont(u8g2_font_6x10_mr);
    u8g2.firstPage();

    do
    {
      u8g2.setCursor(10, 20);
      u8g2.print("Close Valve...");
    } while (u8g2.nextPage());

    // Do a Valve calibration
    // Full Steps + 10 more to close position
    Serial.print("Set Run Current: ");
    Serial.println(EXV.runCurrent);

    driver.shaft(false);

    for (int i = EXV.steps + 10; i > 0; i--)
    {
      digitalWrite(stStepPin, HIGH);
      delayMicroseconds(pulsDelay);
      digitalWrite(stStepPin, LOW);
      delayMicroseconds(pulsDelay);
    }

    // Reset encoder counts
    encoder.clearCount();

    // Reset all counters
    selPercCount =       // Percent selected
        selStpCount =    // Steps selected
        actPercCount =   // Percent actual
        actStpCount = 0; // Steps actual
  }
}

void go(int steps)
{
  for (int i = steps; i > 0; i--)
  {
    digitalWrite(stStepPin, HIGH);
    delayMicroseconds(pulsDelay);
    digitalWrite(stStepPin, LOW);
    delayMicroseconds(pulsDelay);
  }
}

void CoreTask0( void * parameter ) 
{ 
    disableCore0WDT();

  for (;;) 
  { 
    
   if (move)
  {

    if (diffCount > 0)
    {
      Serial.println("Open Valve...");
      driver.shaft(true);

      for (int i = diffCount; i > 0; i--)
      {
        actStpCount = actStpCount + 1;
        digitalWrite(stStepPin, HIGH);
        delayMicroseconds(pulsDelay);
        digitalWrite(stStepPin, LOW);
        delayMicroseconds(pulsDelay);
      }
    }

    if (diffCount < 0)
    {
      Serial.println("Close Valve...");
      driver.shaft(false);

      for (int i = diffCount; i < 0; i++)
      {
        actStpCount = actStpCount - 1;
        digitalWrite(stStepPin, HIGH);
        delayMicroseconds(pulsDelay);
        digitalWrite(stStepPin, LOW);
        delayMicroseconds(pulsDelay);
      }
    }

    
    move = false;
  }

  yield();
  delay(500);
  } 
} 



//
// SETUP
//
void setup()
{

  xTaskCreatePinnedToCore(CoreTask0,"CPU_0",1000,NULL,1,&Core0TaskHnd,0);
  

  // PinModes
  //
  // Input
  pinMode(stEnPin, OUTPUT);
  pinMode(stStepPin, OUTPUT);
  pinMode(stDirPin, OUTPUT);
  pinMode(powerPin, OUTPUT);


  digitalWrite(powerPin, LOW);
  digitalWrite(stEnPin, LOW);

  // Encoder Setup
  //
  ESP32Encoder::useInternalWeakPullResistors = UP; // Enable the weak pull up/down resistors

  // encoder.attachHalfQuad(19, 18);
  encoder.attachSingleEdge(encAPin, encBPin);
  encoder.setFilter(1023); // set starting count value after attaching
  encoder.clearCount();

  // Button attach
  //
  pushButton.attachClick(Click);
  pushButton.attachDoubleClick(DoubleClick);
  pushButton.attachLongPressStart(LongPressStart);
  // pushButton.attachLongPressStop(upLongPressStop);
  // pushButton.attachDuringLongPress(upDuring);
  // pushButton.attachMultiClick(upMultiClick);

  // Start Comunications
  // u8g2 Display
  u8g2.begin();
  u8g2.setFont(u8g2_font_6x10_mf);
  // Serial Monitor
  Serial.begin(115200);
  // Serial UART to TMC
  Serial2.begin(115200); // HW UART drivers

  driver.begin();       // SPI: Init CS pins and possible SW SPI pins
  driver.toff(0);       // Enables driver in software
  driver.microsteps(0); // Set microsteps to 1/16th
  driver.rms_current(500, 0.5);
  driver.en_spreadCycle(false); // Toggle spreadCycle on TMC2208/2209/2224
  driver.pwm_autoscale(true);   // Needed for stealthChop

  // Timer Setup
  //
  // set timers to actual
  timer0_last =
      timer1_last =
          timer2_last =
              timer3_last =
                  micros();

  do
  {

    pushButton.tick();

    encCount = encoder.getCount();

    // Generate 'next' impulse from encoder
    if (encCount > encCount_last)
    {
      next = true;
      cycle = false;
      Serial.print("next = ");
      Serial.println(next);

      encCount_last = encCount;

    }

    // Generate 'prev' impulse from encoder
    if (encCount < encCount_last)
    {
      prev = true;
      cycle = false;
      Serial.print("prev = ");
      Serial.println(prev);

      encCount_last = encCount;
 
    }

    // Reset the 'next'/'prev' impulse after next cycle if set
    if (cycle and (prev or next))
    {
      prev = false;
      next = false;
      cycle = 0;

      Serial.println("reset");
    }

    if (next)
    {
      if (item < 2)
      {
        item = item + 1;
        Serial.println(item);
      }
    }

    if (prev)
    {
      if (item > 0)
      {
        item = item - 1;
        Serial.println(item);
      }
    }

    switch (item)
    {
    case 0:
      textValve = "EX4-6";
      if (select)
      {
        EXV = EX4;
        startup = false;
      }
      break;
    case 1:
      textValve = "EX7";
      if (select)
      {
        EXV = EX7;
        startup = false;
      }
      break;
    case 2:
      textValve = "EX8";
      if (select)
      {
        EXV = EX8;
        startup = false;
      }

      break;

    default:
      break;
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
    u8g2.print(textValve);
    u8g2.sendBuffer();

    cycle = true;

  } while (startup);

  u8g2.setFont(u8g2_font_6x10_mr);
  u8g2.firstPage();
  do
  {
    u8g2.setCursor(10, 20);
    u8g2.print("Close Valve...");
  } while (u8g2.nextPage());

  // Do first Move of Valve to close
  driver.toff(5);                                               // Enables driver in software
  driver.rms_current(EXV.runCurrent, EXV.holdCurrentFactor);    // Set motor RMS current

  Serial.print("Set Run Current: ");
  Serial.println(EXV.runCurrent);
  Serial.print("Set Hold Current: ");
  Serial.println(EXV.holdCurrentFactor);

  driver.shaft(false);

  go(EXV.steps + 10);

  encoder.clearCount();

}

//
// LOOP
//

void loop()
{
  // startMicros = micros();

  pushButton.tick();

  u8g2.clearBuffer();
  u8g2.setFontMode(1);
  u8g2.setFont(u8g2_font_6x10_mr);
  int cH = u8g2.getMaxCharHeight(); // Letter height
  int cW = u8g2.getMaxCharWidth();

  // Row #1
  u8g2.setCursor(0, cH * 1 - 3);
  u8g2.print(F("Current max:"));
  u8g2.setCursor(cW * 13, cH * 1 - 3);
  u8g2.print(EXV.runCurrent);
  u8g2.setCursor(cW * 17, cH * 1 - 3);
  u8g2.print(F("mA"));
  // Row #2
  u8g2.setCursor(0, cH * 2 - 3);
  u8g2.print(F("Steps max:"));
  u8g2.setCursor(cW * 13, cH * 2 - 3);
  u8g2.print(EXV.steps);
  u8g2.setCursor(cW * 17, cH * 2 - 3);
  u8g2.print(F("stps"));
  // Row #3
  u8g2.setCursor(0, cH * 3 - 3);
  u8g2.print(F("To go: "));
  u8g2.setCursor(cW * 8, cH * 3 - 3);
  u8g2.print(selPercCount);
  u8g2.setCursor(cW * 13, cH * 3 - 3);
  u8g2.print("%");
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
  u8g2.print(actStpCount);
  u8g2.setCursor(cW * 13, 61);
  u8g2.print("steps");
  u8g2.setFont(u8g2_font_10x20_mr);
  u8g2.setCursor(0, 64);
  u8g2.print(actPercCount);
  u8g2.setCursor(35, 64);
  u8g2.print("%");

  u8g2.sendBuffer();

  encCount = encoder.getCount();

  // Generate 'next' impulse from encoder
  if (encCount > encCount_last)
  {
    next = true;
    cycle = false;
    // Serial.print("next = ");
    // Serial.println(next);

    encCount_last = encCount;
  
  }

  // Generate 'prev' impulse from encoder
  if (encCount < encCount_last)
  {
    prev = true;
    cycle = false;
    // Serial.print("prev = ");
    // Serial.println(prev);

    encCount_last = encCount;

  }

  // Reset the 'next'/'prev' impulse after next cycle if set
  if (cycle and (prev or next))
  {
    prev = false;
    next = false;
    cycle = 0;

    Serial.println("reset");
  }

  if (next)
  {
    if (selPercCount < 100)
    {
      selPercCount = selPercCount + 1;
      Serial.println("CU");
      Serial.println(selPercCount);
    }
    else if (selPercCount == 100)
    {
      selPercCount = 0;
      Serial.println("CU to 0");
      Serial.println(selPercCount);
    }
  }

  if (prev)
  {
    if (selPercCount > 0)
    {
      selPercCount = selPercCount - 1;
      Serial.println("CD");
      Serial.println(selPercCount);
    }
    else if (selPercCount == 0)
    {
      selPercCount = 100;
      Serial.println("CD to 100");
      Serial.println(selPercCount);
    }
  }

  selStpCount = EXV.steps * selPercCount / 100;
  actPercCount = actStpCount * 100 / EXV.steps;
  diffCount = (EXV.steps * selPercCount / 100) - actStpCount;



  // if (move)
  // {

  //   if (diffCount > 0)
  //   {
  //     Serial.println("Open Valve...");
  //     driver.shaft(true);

  //     for (int i = diffCount; i > 0; i--)
  //     {
  //       actStpCount = actStpCount + 1;
  //       digitalWrite(stStepPin, HIGH);
  //       delayMicroseconds(pulsDelay);
  //       digitalWrite(stStepPin, LOW);
  //       delayMicroseconds(pulsDelay);
  //     }
  //   }

  //   if (diffCount < 0)
  //   {
  //     Serial.println("Close Valve...");
  //     driver.shaft(false);

  //     for (int i = diffCount; i < 0; i++)
  //     {
  //       actStpCount = actStpCount - 1;
  //       digitalWrite(stStepPin, HIGH);
  //       delayMicroseconds(pulsDelay);
  //       digitalWrite(stStepPin, LOW);
  //       delayMicroseconds(pulsDelay);
  //     }
  //   }

    
  //   move = false;
  // }
 

  cycle = true;

  if (micros() - timer0_last >= timer0)
  {

    timer0_last = micros();
    status = driver.DRV_STATUS();

    statOLa = bitRead(status, 6);
    statOLb = bitRead(status, 7);
    statS2vsa = bitRead(status, 4);
    statS2vsb = bitRead(status, 5);
    statS2ga = bitRead(status, 2);
    statS2gb = bitRead(status, 3);
    statOT = bitRead(status, 0);

    if (statOLa and not statOLb)
    {
      textOL = "A";
    }
    else if (statOLb and not statOLa)
    {
      textOL = "B";
    }
    else if (statOLa and statOLb)
    {
      textOL = "A&B";
    }
    else
    {
      textOL = "---";
    }

    if (statS2ga and not statS2gb)
    {
      textSHgnd = "A";
    }
    else if (statS2gb and not statS2ga)
    {
      textSHgnd = "B";
    }
    else if (statS2ga and statS2gb)
    {
      textSHgnd = "A&B";
    }
    else
    {
      textSHgnd = "---";
    }

    if (statS2vsa and not statS2vsb)
    {
      textSHph = "A";
    }
    else if (statS2vsb and not statS2vsa)
    {
      textSHph = "B";
    }
    else if (statS2vsa and statS2vsb)
    {
      textSHph = "A&B";
    }
    else
    {
      textSHph = "---";
    }

    if (statOT)
    {
      textOT = "!";
      digitalWrite(stEnPin, HIGH);
    }
  }

  // stopMicros = micros();
  // durationMicros = stopMicros - startMicros;
  // Serial.print("CycleTime = ");
  // Serial.println(durationMicros);
}
