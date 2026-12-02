#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <driver/rmt.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include "ESP32Encoder.h"
#include <U8g2lib.h>
#include "TMCStepper.h"
#include "OneButton.h"
#include "control_page.h"

// PIN Definitions
//
#define stEnPin 5    // Stepper Enable
#define stDirPin 32  // Stepper Direction (temporarily safe GPIO; PCB rewiring required)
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
#define SERIAL_PORT Serial2 // TMC2209 UART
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

// Variable declarations
//
bool startup = true;
bool safetyAcknowledged = false;
bool hotspotAcknowledged = false;
int encCount, encCount_last;
int selPercCount, // Percent selected
    selStpCount,  // Steps selected
    actPercCount, // Percent actual
    diffCount;    // difference
int actStpCount = 0;

bool move = false;
bool next = false, prev = false, sel = false;
int item = 0;
bool cycle = false;
bool driverDisabledByFault = false;

enum class MotionState : uint8_t
{
  Idle,
  Moving,
  Homing
};

struct MotionCommand
{
  int steps;
  bool opening;
  int positionDeltaPerStep;
  bool resetPositionAfter;
};

QueueHandle_t motionQueue = nullptr;
portMUX_TYPE motionMux = portMUX_INITIALIZER_UNLOCKED;
MotionState motionState = MotionState::Idle;
bool homingCompleted = false;
bool motionCancelRequested = false;
WebServer controlServer(80);
DNSServer controlDnsServer;
const char *const controlSsid = "EXV-Control";
const char *const controlPassword = "EXV-Control";
const char *const controlDomain = "exv-control.iat";
bool controlServerStarted = false;
bool controlDnsStarted = false;
bool reselectRequested = false;

String textValve, textOL, textSHph, textSHgnd, textOT;

constexpr uint32_t statusPollIntervalUs = 10000;
uint32_t statusPollLastUs;
constexpr rmt_channel_t stepRmtChannel = RMT_CHANNEL_0;
constexpr int stepPulseBatchSize = 32;

// Valve Settings
//
struct valve
{
  int runCurrent;
  float holdCurrentFactor;
  int steps;
  int homingSteps;
  int pulseHalfPeriodUs;
};
// run current (mA RMS), hold factor, usable steps, homing steps, pulse half-period (us)
const valve EX4 = {500, 0.2, 750, 750, 1000};    // EX4..6: 500 steps/s
const valve EX7 = {750, 0.3, 1600, 1600, 1000};  // EX7: 500 steps/s
const valve EX8 = {800, 0.6, 2600, 2600, 1000};  // EX8: 500 steps/s
const valve ETS25 = {100, 0.5, 2625, 2785, 1667}; // 300 steps/s; homing covers 2625 + 160-step tolerance
valve EXV;
valve customValve;
bool customValveLoaded = false;
String customValveName;

//
// Functions
//
MotionState getMotionState()
{
  portENTER_CRITICAL(&motionMux);
  const MotionState state = motionState;
  portEXIT_CRITICAL(&motionMux);
  return state;
}

int getActualSteps()
{
  portENTER_CRITICAL(&motionMux);
  const int steps = actStpCount;
  portEXIT_CRITICAL(&motionMux);
  return steps;
}

bool submitMotion(const MotionCommand &command, MotionState state)
{
  portENTER_CRITICAL(&motionMux);
  if (motionState != MotionState::Idle)
  {
    portEXIT_CRITICAL(&motionMux);
    return false;
  }

  motionCancelRequested = false;
  motionState = state;
  portEXIT_CRITICAL(&motionMux);

  if (xQueueSend(motionQueue, &command, 0) == pdPASS)
  {
    return true;
  }

  portENTER_CRITICAL(&motionMux);
  motionCancelRequested = false;
  motionState = MotionState::Idle;
  portEXIT_CRITICAL(&motionMux);
  return false;
}

bool requestMotionCancel()
{
  portENTER_CRITICAL(&motionMux);
  const bool canCancel = motionState == MotionState::Moving;
  if (canCancel)
  {
    motionCancelRequested = true;
  }
  portEXIT_CRITICAL(&motionMux);
  return canCancel;
}

bool takeHomingCompleted()
{
  portENTER_CRITICAL(&motionMux);
  const bool completed = homingCompleted;
  homingCompleted = false;
  portEXIT_CRITICAL(&motionMux);
  return completed;
}

bool initializeStepOutput()
{
  rmt_config_t config = RMT_DEFAULT_CONFIG_TX(static_cast<gpio_num_t>(stStepPin), stepRmtChannel);
  config.clk_div = 80;
  config.tx_config.loop_en = false;
  config.tx_config.carrier_en = false;
  config.tx_config.idle_output_en = true;
  config.tx_config.idle_level = RMT_IDLE_LEVEL_LOW;

  return rmt_config(&config) == ESP_OK &&
         rmt_driver_install(stepRmtChannel, 0, 0) == ESP_OK;
}

void motorTask(void *parameter)
{
  MotionCommand command;

  for (;;)
  {
    if (xQueueReceive(motionQueue, &command, portMAX_DELAY) == pdPASS)
    {
      driver.shaft(command.opening);

      int completedSteps = 0;
      bool transmissionFailed = false;
      while (completedSteps < command.steps)
      {
        portENTER_CRITICAL(&motionMux);
        const bool cancelRequested = motionCancelRequested;
        portEXIT_CRITICAL(&motionMux);
        if (cancelRequested)
        {
          break;
        }

        const int batchSteps = min(stepPulseBatchSize, command.steps - completedSteps);
        const int halfPeriodUs = EXV.pulseHalfPeriodUs;
        rmt_item32_t pulseItems[stepPulseBatchSize * 2];
        int itemCount = 0;

        for (int i = 0; i < batchSteps; i++)
        {
          if (halfPeriodUs <= 32767)
          {
            pulseItems[itemCount].level0 = 1;
            pulseItems[itemCount].duration0 = halfPeriodUs;
            pulseItems[itemCount].level1 = 0;
            pulseItems[itemCount].duration1 = halfPeriodUs;
            itemCount++;
          }
          else
          {
            pulseItems[itemCount].level0 = 1;
            pulseItems[itemCount].duration0 = 32767;
            pulseItems[itemCount].level1 = 1;
            pulseItems[itemCount].duration1 = halfPeriodUs - 32767;
            itemCount++;
            pulseItems[itemCount].level0 = 0;
            pulseItems[itemCount].duration0 = 32767;
            pulseItems[itemCount].level1 = 0;
            pulseItems[itemCount].duration1 = halfPeriodUs - 32767;
            itemCount++;
          }
        }

        if (rmt_write_items(stepRmtChannel, pulseItems, itemCount, true) != ESP_OK)
        {
          Serial.println(F("RMT failed to transmit step pulses."));
          driver.toff(0);
          digitalWrite(stEnPin, HIGH);
          driverDisabledByFault = true;
          transmissionFailed = true;
          break;
        }

        completedSteps += batchSteps;
        if (command.positionDeltaPerStep != 0)
        {
          portENTER_CRITICAL(&motionMux);
          actStpCount += command.positionDeltaPerStep * batchSteps;
          portEXIT_CRITICAL(&motionMux);
        }
      }

      portENTER_CRITICAL(&motionMux);
      if (command.resetPositionAfter && !transmissionFailed)
      {
        actStpCount = 0;
        homingCompleted = true;
      }
      motionCancelRequested = false;
      motionState = MotionState::Idle;
      portEXIT_CRITICAL(&motionMux);
    }
  }
}

void showMotorTaskError()
{
  Serial.println(F("Failed to initialize motor control."));
  driver.toff(0);
  digitalWrite(stEnPin, HIGH);

  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x10_mr);
  u8g2.setCursor(0, 20);
  u8g2.print(F("Motor Control Error"));
  u8g2.sendBuffer();

  while (true)
  {
    delay(1000);
  }
}

void Click()
{
  Serial.println("Click");

  if (startup)
  {
    if (!hotspotAcknowledged)
    {
      hotspotAcknowledged = true;
    }
    else if (!safetyAcknowledged)
    {
      safetyAcknowledged = true;
    }
    else
    {
      sel = true;
    }
  }
  else
  {
    if (!driverDisabledByFault)
    {
      const MotionState currentState = getMotionState();
      if (currentState == MotionState::Moving)
      {
        if (requestMotionCancel())
        {
          Serial.println(F("Move cancellation requested."));
        }
      }
      else if (currentState == MotionState::Idle)
      {
        move = true;
      }
    }
  }
}

void DoubleClick()
{
  Serial.println("DoubleClick");

  if (!startup && getMotionState() == MotionState::Idle)
  {
    reselectRequested = true;
  }
}

void LongPressStart()
{
  Serial.println("LongPress");

  if (!startup && !driverDisabledByFault && getMotionState() == MotionState::Idle)
  {
    const MotionCommand command = {EXV.homingSteps + 10, false, 0, true};
    if (!submitMotion(command, MotionState::Homing))
    {
      Serial.println(F("Homing request could not be queued."));
    }
  }
}

bool parseControlInt(const String &name, int minimum, int maximum, int &value)
{
  if (!controlServer.hasArg(name))
  {
    return false;
  }

  const String rawValue = controlServer.arg(name);
  if (rawValue.length() == 0)
  {
    return false;
  }

  for (size_t i = 0; i < rawValue.length(); i++)
  {
    if (!isDigit(rawValue[i]))
    {
      return false;
    }
  }

  const long parsedValue = rawValue.toInt();
  if (parsedValue < minimum || parsedValue > maximum)
  {
    return false;
  }

  value = static_cast<int>(parsedValue);
  return true;
}

bool isValidValveName(const String &name)
{
  if (name.length() == 0 || name.length() > 16)
  {
    return false;
  }

  for (size_t i = 0; i < name.length(); i++)
  {
    const char character = name[i];
    if (!isAlphaNumeric(character) && character != ' ' && character != '_' && character != '-')
    {
      return false;
    }
  }

  return true;
}

void sendControlError(int statusCode, const char *message)
{
  String response = "{\"error\":\"";
  response += message;
  response += "\"}";
  controlServer.send(statusCode, "application/json", response);
}

String motionStateName(MotionState state)
{
  switch (state)
  {
  case MotionState::Moving:
    return "moving";
  case MotionState::Homing:
    return "homing";
  default:
    return "idle";
  }
}

void handleControlStatus()
{
  const char *stage = !hotspotAcknowledged
                          ? "hotspot"
                          : (!safetyAcknowledged ? "safety" : (startup ? "select" : "ready"));
  const int steps = startup ? 0 : EXV.steps;
  const int actualSteps = startup ? 0 : getActualSteps();
  const int stepRate = startup || EXV.pulseHalfPeriodUs == 0
                           ? 0
                           : (500000 + EXV.pulseHalfPeriodUs / 2) / EXV.pulseHalfPeriodUs;
  const String motion = motionStateName(getMotionState());

  String response = "{\"stage\":\"";
  response += stage;
  response += "\",\"motion\":\"";
  response += motion;
  response += "\",\"valve\":\"";
  response += textValve;
  response += "\",\"steps\":";
  response += String(steps);
  response += ",\"homingSteps\":";
  response += String(startup ? 0 : EXV.homingSteps);
  response += ",\"currentMa\":";
  response += String(startup ? 0 : EXV.runCurrent);
  response += ",\"holdPercent\":";
  response += String(startup ? 0 : static_cast<int>(EXV.holdCurrentFactor * 100.0f));
  response += ",\"rate\":";
  response += String(stepRate);
  response += ",\"actualSteps\":";
  response += String(actualSteps);
  response += ",\"targetPercent\":";
  response += String(selPercCount);
  response += ",\"fault\":";
  response += driverDisabledByFault ? "true" : "false";
  response += ",\"ssid\":\"";
  response += controlSsid;
  response += "\",\"password\":\"";
  response += controlPassword;
  response += "\",\"domain\":\"";
  response += controlDomain;
  response += "\",\"ip\":\"";
  response += WiFi.softAPIP().toString();
  response += "\"}";
  controlServer.send(200, "application/json", response);
}

void handleControlAcknowledge()
{
  if (!startup)
  {
    sendControlError(409, "Startup acknowledgements are no longer required.");
    return;
  }

  if (!hotspotAcknowledged)
  {
    hotspotAcknowledged = true;
  }
  else if (!safetyAcknowledged)
  {
    safetyAcknowledged = true;
  }
  else
  {
    sendControlError(409, "There is nothing to acknowledge.");
    return;
  }

  controlServer.send(200, "application/json", "{\"ok\":true}");
}

void handleControlSelect()
{
  if (!safetyAcknowledged || !hotspotAcknowledged)
  {
    sendControlError(403, "Acknowledge the safety and hotspot screens first.");
    return;
  }
  if (!startup)
  {
    sendControlError(409, "Valve selection is only available during startup.");
    return;
  }
  if (!controlServer.hasArg("valve"))
  {
    sendControlError(400, "Missing valve profile.");
    return;
  }

  const String selectedValve = controlServer.arg("valve");
  if (selectedValve == "EX4")
  {
    EXV = EX4;
    textValve = "EX4-6";
  }
  else if (selectedValve == "EX7")
  {
    EXV = EX7;
    textValve = "EX7";
  }
  else if (selectedValve == "EX8")
  {
    EXV = EX8;
    textValve = "EX8";
  }
  else if (selectedValve == "ETS25")
  {
    EXV = ETS25;
    textValve = "ETS25";
  }
  else if (selectedValve == "custom" && customValveLoaded)
  {
    EXV = customValve;
    textValve = customValveName;
  }
  else
  {
    sendControlError(400, "Unknown or incomplete valve profile.");
    return;
  }

  startup = false;
  sel = false;
  controlServer.send(200, "application/json", "{\"ok\":true}");
}

void handleCustomValve()
{
  if (!safetyAcknowledged || !hotspotAcknowledged || !startup)
  {
    sendControlError(409, "Custom profiles can only be applied during startup selection.");
    return;
  }

  const String name = controlServer.arg("name");
  int runCurrent = 0;
  int holdPercent = 0;
  int steps = 0;
  int homingSteps = 0;
  int rate = 0;
  if (!isValidValveName(name) ||
      !parseControlInt("runCurrent", 10, 1500, runCurrent) ||
      !parseControlInt("holdPercent", 0, 100, holdPercent) ||
      !parseControlInt("steps", 1, 50000, steps) ||
      !parseControlInt("homingSteps", steps, 55000, homingSteps) ||
      !parseControlInt("rate", 10, 1000, rate))
  {
    sendControlError(400, "Invalid profile. Check name, current, steps, homing steps, and rate.");
    return;
  }

  const int pulseHalfPeriodUs = (500000 + rate / 2) / rate;
  customValve = {runCurrent, holdPercent / 100.0f, steps, homingSteps, pulseHalfPeriodUs};
  customValveName = name;
  customValveLoaded = true;
  controlServer.send(200, "application/json", "{\"ok\":true}");
}

void handleControlTarget()
{
  if (startup)
  {
    sendControlError(409, "Select a valve first.");
    return;
  }

  int targetPercent = 0;
  if (!parseControlInt("percent", 0, 100, targetPercent))
  {
    sendControlError(400, "Target must be between 0 and 100 percent.");
    return;
  }

  selPercCount = targetPercent;
  controlServer.send(200, "application/json", "{\"ok\":true}");
}

void handleControlMove()
{
  if (startup)
  {
    sendControlError(409, "Select a valve first.");
    return;
  }
  if (driverDisabledByFault)
  {
    sendControlError(423, "The driver is disabled because of a fault.");
    return;
  }
  if (getMotionState() != MotionState::Idle)
  {
    sendControlError(409, "The motor is already moving.");
    return;
  }

  move = true;
  controlServer.send(200, "application/json", "{\"ok\":true}");
}

void handleControlStop()
{
  if (!requestMotionCancel())
  {
    sendControlError(409, "There is no cancellable movement.");
    return;
  }

  controlServer.send(200, "application/json", "{\"ok\":true}");
}

void handleControlHome()
{
  if (startup)
  {
    sendControlError(409, "Select a valve first.");
    return;
  }
  if (driverDisabledByFault)
  {
    sendControlError(423, "The driver is disabled because of a fault.");
    return;
  }
  if (!submitMotion({EXV.homingSteps + 10, false, 0, true}, MotionState::Homing))
  {
    sendControlError(409, "Homing requires an idle motor.");
    return;
  }

  move = false;
  controlServer.send(200, "application/json", "{\"ok\":true}");
}

void handleControlReselect()
{
  if (startup)
  {
    sendControlError(409, "Valve selection is already active.");
    return;
  }
  if (getMotionState() != MotionState::Idle)
  {
    sendControlError(409, "Wait until the motor is idle before changing the valve.");
    return;
  }

  move = false;
  reselectRequested = true;
  controlServer.send(200, "application/json", "{\"ok\":true}");
}

void serveControlPage()
{
  controlServer.send_P(200, "text/html; charset=utf-8", CONTROL_PAGE);
}

void redirectToControlPage()
{
  String destination = "http://";
  destination += controlDomain;
  destination += "/";
  controlServer.sendHeader("Location", destination, true);
  controlServer.send(302, "text/plain", "Redirecting to EXV control page.");
}

void startControlServer()
{
  WiFi.mode(WIFI_AP);
  const IPAddress apIp(192, 168, 4, 1);
  if (!WiFi.softAPConfig(apIp, apIp, IPAddress(255, 255, 255, 0)))
  {
    Serial.println(F("Failed to configure control access point."));
    return;
  }

  if (!WiFi.softAP(controlSsid, controlPassword))
  {
    Serial.println(F("Failed to start control access point."));
    return;
  }

  controlDnsStarted = controlDnsServer.start(53, "*", WiFi.softAPIP());
  if (!controlDnsStarted)
  {
    Serial.println(F("Failed to start captive portal DNS."));
  }

  controlServer.on("/", HTTP_GET, serveControlPage);
  controlServer.on("/generate_204", HTTP_GET, redirectToControlPage);
  controlServer.on("/gen_204", HTTP_GET, redirectToControlPage);
  controlServer.on("/hotspot-detect.html", HTTP_GET, redirectToControlPage);
  controlServer.on("/library/test/success.html", HTTP_GET, redirectToControlPage);
  controlServer.on("/connecttest.txt", HTTP_GET, redirectToControlPage);
  controlServer.on("/ncsi.txt", HTTP_GET, redirectToControlPage);
  controlServer.on("/redirect", HTTP_GET, redirectToControlPage);
  controlServer.on("/api/status", HTTP_GET, handleControlStatus);
  controlServer.on("/api/acknowledge", HTTP_POST, handleControlAcknowledge);
  controlServer.on("/api/custom", HTTP_POST, handleCustomValve);
  controlServer.on("/api/select", HTTP_POST, handleControlSelect);
  controlServer.on("/api/target", HTTP_POST, handleControlTarget);
  controlServer.on("/api/move", HTTP_POST, handleControlMove);
  controlServer.on("/api/stop", HTTP_POST, handleControlStop);
  controlServer.on("/api/home", HTTP_POST, handleControlHome);
  controlServer.on("/api/reselect", HTTP_POST, handleControlReselect);
  controlServer.onNotFound([]()
                           { redirectToControlPage(); });
  controlServer.begin();
  controlServerStarted = true;

  Serial.print(F("Control AP: "));
  Serial.println(controlSsid);
  Serial.print(F("Control AP password: "));
  Serial.println(controlPassword);
  Serial.print(F("Control page: http://"));
  Serial.println(WiFi.softAPIP());
}

void serviceControlServer()
{
  if (controlDnsStarted)
  {
    controlDnsServer.processNextRequest();
  }
  if (controlServerStarted)
  {
    controlServer.handleClient();
  }
}

void processReselectRequest()
{
  if (!reselectRequested)
  {
    return;
  }

  if (getMotionState() != MotionState::Idle)
  {
    reselectRequested = false;
    Serial.println(F("Valve reselection ignored while motor is active."));
    return;
  }

  reselectRequested = false;
  driver.toff(0);
  digitalWrite(stEnPin, HIGH);
  move = false;
  delay(300);
  ESP.restart();
}

//
// SETUP
//
void setup()
{

  Serial.begin(115200);
  delay(100);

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

  encoder.attachSingleEdge(encAPin, encBPin);
  encoder.setFilter(1023); // set starting count value after attaching
  encoder.clearCount();

  // Button attach
  //
  pushButton.attachClick(Click);
  pushButton.attachDoubleClick(DoubleClick);
  pushButton.attachLongPressStart(LongPressStart);
  // Start communications
  // u8g2 Display
  u8g2.begin();
  u8g2.setFont(u8g2_font_6x10_mf);
  // Serial UART to TMC
  Serial2.begin(115200); // TMC2209 UART

  driver.begin();       // Initialize the TMC2209 UART
  driver.toff(0);       // Keep motor outputs disabled until a valve is selected
  driver.microsteps(0); // TMCStepper uses 0 for full-step mode
  driver.en_spreadCycle(false); // Use stealthChop
  driver.pwm_autoscale(true);   // Needed for stealthChop

  statusPollLastUs = micros();

  startControlServer();

  while (!hotspotAcknowledged)
  {
    serviceControlServer();
    pushButton.tick();

    u8g2.clearBuffer();
    u8g2.setFontMode(1);
    u8g2.setFont(u8g2_font_6x10_mr);
    u8g2.setCursor(0, 10);
    u8g2.print(F("Hotspot-Info"));
    u8g2.setCursor(0, 22);
    u8g2.print(F("WLAN: "));
    u8g2.print(controlSsid);
    u8g2.setCursor(0, 32);
    u8g2.print(F("Pass: "));
    u8g2.print(controlPassword);
    u8g2.setCursor(0, 44);
    u8g2.print(F("Web: http://"));
    u8g2.setCursor(0, 55);
    u8g2.print(controlDomain);
    u8g2.sendBuffer();

    yield();
    delay(10);
  }

  while (!safetyAcknowledged)
  {
    serviceControlServer();
    pushButton.tick();

    u8g2.clearBuffer();
    u8g2.setFontMode(1);
    u8g2.setFont(u8g2_font_10x20_mr);
    u8g2.setCursor(0, 19);
    u8g2.print(F("ACHTUNG!"));

    u8g2.setFont(u8g2_font_6x10_mr);
    u8g2.setCursor(0, 31);
    u8g2.print(F("Ventil nicht bei"));
    u8g2.setCursor(0, 41);
    u8g2.print(F("aktiviertem Treiber"));
    u8g2.setCursor(0, 51);
    u8g2.print(F("an- oder abstecken!"));
    u8g2.sendBuffer();

    yield();
    delay(10);
  }

  do
  {

    serviceControlServer();
    if (!startup)
    {
      break;
    }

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
      cycle = false;

      Serial.println("reset");
    }

    if (next)
    {
      if (item < 3)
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
      if (sel)
      {
        EXV = EX4;
        startup = false;
        sel = false;
      }
      break;
    case 1:
      textValve = "EX7";
      if (sel)
      {
        EXV = EX7;
        startup = false;
        sel = false;
      }
      break;
    case 2:
      textValve = "EX8";
      if (sel)
      {
        EXV = EX8;
        startup = false;
        sel = false;
      }

      break;
    case 3:
      textValve = "ETS25";
      if (sel)
      {
        EXV = ETS25;
        startup = false;
        sel = false;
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
    u8g2.setFont(u8g2_font_6x10_mr);
    u8g2.setCursor(0, 55);
    u8g2.print(F("WiFi: EXV-Control"));
    u8g2.setCursor(0, 64);
    u8g2.print(F("Pass: "));
    u8g2.print(controlPassword);
    u8g2.sendBuffer();

    cycle = true;
    yield();
    delay(10);

  } while (startup);

  if (!initializeStepOutput())
  {
    showMotorTaskError();
  }

  motionQueue = xQueueCreate(1, sizeof(MotionCommand));
  if (motionQueue == nullptr)
  {
    showMotorTaskError();
  }

  // RMT handles pulse timing while this task blocks until each batch completes.
  if (xTaskCreatePinnedToCore(motorTask, "MotorTask", 4096, nullptr, 1, nullptr, 0) != pdPASS)
  {
    vQueueDelete(motionQueue);
    motionQueue = nullptr;
    showMotorTaskError();
  }

  driver.toff(5);                                               // Enable motor outputs
  driver.rms_current(EXV.runCurrent, EXV.holdCurrentFactor);    // Set motor RMS current

  Serial.print("Set Run Current: ");
  Serial.println(EXV.runCurrent);
  Serial.print("Set Hold Current: ");
  Serial.println(EXV.holdCurrentFactor);

  const MotionCommand initialHoming = {EXV.homingSteps + 10, false, 0, true};
  if (!submitMotion(initialHoming, MotionState::Homing))
  {
    showMotorTaskError();
  }

}

//
// LOOP
//

void loop()
{
  serviceControlServer();
  pushButton.tick();
  processReselectRequest();

  if (takeHomingCompleted())
  {
    encoder.clearCount();
    encCount = encCount_last = encoder.getCount();
    selPercCount = 0;
    selStpCount = 0;
    actPercCount = 0;
    diffCount = 0;
    move = false;
  }

  const MotionState currentMotionState = getMotionState();
  const int currentSteps = getActualSteps();
  actPercCount = currentSteps * 100 / EXV.steps;

  u8g2.clearBuffer();
  u8g2.setFontMode(1);
  if (currentMotionState == MotionState::Homing)
  {
    u8g2.setFont(u8g2_font_6x10_mr);
    u8g2.setCursor(10, 20);
    u8g2.print(F("Close Valve..."));
  }
  else
  {
    u8g2.setFont(u8g2_font_6x10_mr);
    const int cH = u8g2.getMaxCharHeight();
    const int cW = u8g2.getMaxCharWidth();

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
    u8g2.print(currentSteps);
    u8g2.setCursor(cW * 13, 61);
    u8g2.print("steps");
    u8g2.setFont(u8g2_font_10x20_mr);
    u8g2.setCursor(0, 64);
    u8g2.print(actPercCount);
    u8g2.setCursor(35, 64);
    u8g2.print("%");
  }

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
    cycle = false;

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
  const int stepsBeforeMove = getActualSteps();
  actPercCount = stepsBeforeMove * 100 / EXV.steps;
  diffCount = selStpCount - stepsBeforeMove;

  if (move && getMotionState() == MotionState::Idle)
  {
    if (driverDisabledByFault)
    {
      Serial.println("Move ignored: driver disabled by fault.");
      move = false;
    }
    else if (diffCount != 0)
    {
      const bool opening = diffCount > 0;
      const MotionCommand command = {abs(diffCount), opening, opening ? 1 : -1, false};
      if (submitMotion(command, MotionState::Moving))
      {
        Serial.println(opening ? "Open Valve..." : "Close Valve...");
        move = false;
      }
      else
      {
        Serial.println(F("Move request could not be queued."));
      }
    }
    else
    {
      move = false;
    }
  }
 

  cycle = true;

  if (getMotionState() == MotionState::Idle &&
      static_cast<uint32_t>(micros() - statusPollLastUs) >= statusPollIntervalUs)
  {
    statusPollLastUs = micros();
    const uint32_t driverStatus = driver.DRV_STATUS();

    const bool statOLa = bitRead(driverStatus, 6);
    const bool statOLb = bitRead(driverStatus, 7);
    const bool statS2vsa = bitRead(driverStatus, 4);
    const bool statS2vsb = bitRead(driverStatus, 5);
    const bool statS2ga = bitRead(driverStatus, 2);
    const bool statS2gb = bitRead(driverStatus, 3);
    const bool statOT = bitRead(driverStatus, 0);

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
      driverDisabledByFault = true;
    }
    else if (driverDisabledByFault)
    {
      // The driver stays disabled until restart, even after the warning clears.
      textOT = "OFF";
    }
    else
    {
      textOT = "";
    }
  }

  yield();
  delay(10);
}
