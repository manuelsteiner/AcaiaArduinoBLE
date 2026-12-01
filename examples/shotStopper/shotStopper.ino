/*
  shotStopper.ino - Example of using an acaia scale to brew by weight with an espresso machine

  Immediately Connects to a nearby acaia scale, 
  tare's the scale when the "in" gpio is triggered (active low),
  and then triggers the "out" gpio to stop the shot once ( goalWeight - weightOffset ) is achieved.

  Tested on a Acaia Pyxis, Arduino nano ESP32, and La Marzocco GS3. 

  Note that only the EEPROM library only supports ESP32-based controllers.

  To set the Weight over BLE, use a BLE app such as LightBlue to connect
  to the "shotStopper" BLE device and read/write to the weight characteristic,
  otherwise the weight is defaulted to 36g.

  Created by Tate Mazer, 2023.

  Released under the MIT license.

  https://github.com/tatemazer/AcaiaArduinoBLE

*/

#include <AcaiaArduinoBLE.h>
#include <utility/HCI.h>  // aclPacketsFree() for the weight curve (added in the vendored ArduinoBLE)
#include <EEPROM.h>

#define MAX_OFFSET 5                // In case an error in brewing occured
#define MIN_SHOT_DURATION_S 3       //Useful for flushing the group.
                                    // This ensure that the system will ignore
                                    // "shots" that last less than this duration
#define MAX_SHOT_DURATION_S 50      //Primarily useful for latching switches, since user
                                    // looses control of the paddle once the system
                                    // latches.
#define BUTTON_READ_PERIOD_MS 5
#define DRIP_DELAY_S          3     // Time after the shot ended to measure the final weight

#define EEPROM_SIZE 2  // This is 1-Byte
#define WEIGHT_ADDR 0  // Use the first byte of EEPROM to store the goal weight
#define OFFSET_ADDR 1  

#define DEBUG false

#define N 10                        // Number of datapoints used to calculate trend line
#define MAX_DATAPOINTS 1000         // Capacity of the shot weight/time arrays

//User defined***
#define MOMENTARY false       //Define brew switch style. 
                              // True for momentary switches such as GS3 AV, Silvia Pro
                              // false for latching switches such as Linea Mini/Micra
#define REEDSWITCH false      // Set to true if the brew state is being determined 
                              //  by a reed switch attached to the brew solenoid
#define AUTOTARE true         // Automatically tare when shot is started 
                              // Will tare also 3 seconds after a latching switch brew for non-bookoo scales
                              // (as defined by MOMENTARY)
#define CAN_TARE_START_TIMER false // If set, reset timer, start timer and tare are done in one command (supported by Bookoo scales only)
#define TIMER_ONLY false      // disables brew by weight functionality, and only automates the timer/tare
//***************

// Board Hardware 
#ifdef ARDUINO_ESP32S3_DEV
  #define LED_RED     46
  #define LED_BLUE    45
  #define LED_GREEN   47
  #define IN          21
  #define OUT         38
  #define REED_IN     18
#elifdef ARDUINO_ESP32C3_DEV
  #define LED_RED     21
  #define LED_BLUE    10
  #define LED_GREEN   20
  #define IN          8
  #define OUT         6
  #define REED_IN     7
#else //todo: find nano esp32 identifier
  //LED's are defined by framework
  #define IN          10
  #define OUT         11
  #define REED_IN     9
#endif 

#define BUTTON_STATE_ARRAY_LENGTH 31

typedef enum {BUTTON, WEIGHT, TIME, DISCONNECT, UNDEF, REMOTE} ENDTYPE; // REMOTE: stop from the hub

// RGB Colors {Red,Green,Blue}
int RED[3] = {255, 0, 0};
int GREEN[3] = {0, 255, 0};
int BLUE[3] = {0, 0, 255};
int MAGENTA[3] = {255, 0, 255};
int CYAN[3] = {0, 255, 255};
int YELLOW[3] = {255, 255, 0};
int WHITE[3] = {255, 255, 255};
int OFF[3] = {0,0,0};
int currentColor[3] = {0,0,0};

AcaiaArduinoBLE scale(DEBUG);
static unsigned long lastConnectAttempt = 0;
float currentWeight = 0;
uint8_t goalWeight = 0;      // Goal Weight to be read from EEPROM
float weightOffset = 0;
float error = 0;
bool offsetCheckPending = false; // learn the offset from the final weight of the last shot
int buttonArr[BUTTON_STATE_ARRAY_LENGTH];            // last 4 readings of the button

// button 
int in = REEDSWITCH ? REED_IN : IN;
bool buttonPressed = false; //physical status of button
bool buttonLatched = false; //electrical status of button
unsigned long lastButtonRead_ms = 0;
int newButtonState = 0;

struct Shot {
  float start_timestamp_s; // Relative to runtime
  float shotTimer;         // Reset when the final drip measurement is made
  float end_s;             // Number of seconds after the shot started
  float expected_end_s;    // Estimated duration of the shot
  float weight[MAX_DATAPOINTS]; // A scatter plot of the weight measurements, along with time_s[]
  float time_s[MAX_DATAPOINTS]; // Number of seconds after the shot starte
  int datapoints;          // Number of datapoitns in the scatter plot
  bool brewing;            // True when actively brewing, otherwise false
  ENDTYPE end;
  bool manual;             // No latch and no automatic stop; the paddle ends the shot
};

//Initialize shot
Shot shot = {0,0,0,0,{},{},0,false,ENDTYPE::UNDEF,false};

//BLE peripheral device
BLEService weightService("0x0FFE"); // create service
BLEByteCharacteristic weightCharacteristic("0xFF11",  BLEWrite | BLERead);

// Telemetry (read + notify). Apps that only use 0xFF11 are unaffected.
typedef enum {ST_IDLE = 0, ST_BREWING = 1, ST_LATCHED = 2, ST_STOPPED = 3, ST_COMPLETED = 4} SHOTSTATUS;
#define LINK_SCALE 0x01
#define LINK_READY 0x02
BLEByteCharacteristic          statusCharacteristic("0xFF12", BLERead | BLENotify);
BLEUnsignedShortCharacteristic timeCharacteristic(  "0xFF13", BLERead | BLENotify);
BLEUnsignedShortCharacteristic yieldCharacteristic( "0xFF14", BLERead | BLENotify);
BLEByteCharacteristic          linkCharacteristic(  "0xFF15", BLERead | BLENotify);
// 1 = the next shot is manual (written by the hub, RAM only); anything else = 0 (auto stop)
BLEByteCharacteristic          manualCharacteristic("0xFF16", BLERead | BLEWrite | BLENotify);
bool manualWrittenDuringShot = false; // an arm made during a manual shot survives its end
float yieldDue_s = 0;  // when to report the final yield, 0 = nothing pending

// Remote runs started by the hub (0xFF17 command, 0xFF18 run state); see FORK.md.
// One owner per run: while the hub owns a run the paddle input is ignored.
#define CMD_LEN 4                 // op, a, b, c
#define REMOTE_MAX_ON_S 15        // hard limits, whatever the hub sends
#define REMOTE_MAX_OFF_S 30
#define REMOTE_MAX_CYCLES 10
#define SCALE_FRESH_MS 1000        // a hub shot needs a weight this recent
#define PADDLE_OPEN_MS (BUTTON_READ_PERIOD_MS * BUTTON_STATE_ARRAY_LENGTH) // the debounce window
typedef enum {OP_SHOT = 1, OP_STOP = 2, OP_FLUSH = 3, OP_DETERGENT = 4, OP_WATER = 5} REMOTEOP;
typedef enum {SRC_NONE = 0, SRC_PADDLE = 1, SRC_HUB = 2} RUNSOURCE;
typedef enum {PH_IDLE = 0, PH_ON = 1, PH_PAUSE = 2} RUNPHASE;
typedef enum {RF_NONE = 0, RF_BUSY = 1, RF_PADDLE_ON = 2, RF_NO_SCALE = 3, RF_MANUAL = 4, RF_BAD_ARGS = 5} REFUSAL;
// One byte more than a command, so a longer write is seen (and refused) instead of cut to 4 bytes
BLECharacteristic commandCharacteristic("0xFF17", BLEWrite, CMD_LEN + 1);
// source, kind, phase, cycle, cycles, refusal, seq
BLECharacteristic runCharacteristic("0xFF18", BLERead | BLENotify, 7, true);
struct Remote {
  uint8_t kind;             // 0 = no hub run, else the op that started it
  uint8_t phase, cycle, cycles, on_s, off_s;
  unsigned long phaseEnd_ms;
  bool hold;                // run over, the paddle input has not yet read open for PADDLE_OPEN_MS
  unsigned long paddleOn_ms; // last time the input read on during a hold
  unsigned long holdSince_ms; // when the last hub run ended
  bool paddleWasOn;         // for logging input changes while the hub owns the machine
} remote = {};
uint8_t lastRefusal = RF_NONE;

// Weight curve (0xFF1A, notify only), see FORK.md: one notify per scale sample from the shot start
// until the final yield (0xFF14). seq u16, t u16 (0.1 s since the shot started), w i16 (0.1 g), LE.
// Sent after the stop decision, and only while the controller has spare buffers: a slow or lost
// client misses samples (seq shows the gaps) and can never hold up the stop or the scale link.
BLECharacteristic curveCharacteristic("0xFF1A", BLENotify, 6, true);
struct Curve {
  bool on;            // a brewing run started and its final yield is not reported yet
  bool pending;       // a sample waits to be sent in this loop()
  uint16_t seq;       // samples in this run, sent or not
  uint16_t dropped;   // samples of this run not sent for lack of buffers
  float start_s;      // the run's start, for t during the drip (shot.shotTimer stops at the end)
  uint8_t v[6];
} curve = {};
uint8_t commandSeq = 0;     // counts every command, so a repeated refusal still notifies
bool paddleOn(){ return !digitalRead(in); }  // active low, works without a scale
bool hubOwnsMachine(){ return remote.kind || remote.hold; }
void setStatus(uint8_t v){ if(statusCharacteristic.value() != v) statusCharacteristic.writeValue(v); }
void setLink(uint8_t v){   if(linkCharacteristic.value()   != v) linkCharacteristic.writeValue(v); }

// Apps/displays connected to us. The controller stops advertising when a central connects and
// ArduinoBLE only restarts it on a disconnect, so without this a second client could not connect
// (e.g. the companion app while a display stays connected).
#define MAX_BLE_CLIENTS 2
uint8_t bleClients = 0;
bool readvertise = false;
void onBleConnected(BLEDevice d){
  if(d.address() == scale.address()) return;
  bleClients++; readvertise = true;
  Serial.print("BLE client connected: "); Serial.print(d.address());
  Serial.print(" ("); Serial.print(bleClients); Serial.println(" connected)");
}
void onBleDisconnected(BLEDevice d){
  if(d.address() == scale.address()) return;
  if(bleClients) bleClients--;
  Serial.print("BLE client disconnected: "); Serial.print(d.address());
  Serial.print(" ("); Serial.print(bleClients); Serial.println(" connected)");
}

#include "ota.h"  // over-the-air updates, Wi-Fi setup (Improv), 0xFF19; uses the globals above

void setup() {
  setCpuFrequencyMhz(80);
  Serial.begin(9600);
  EEPROM.begin(EEPROM_SIZE);

  // Get stored setpoint and offset
  goalWeight = EEPROM.read(WEIGHT_ADDR);
  weightOffset = EEPROM.read(OFFSET_ADDR)/10.0;
  Serial.print("Goal Weight retrieved: ");
  Serial.println(goalWeight);
  Serial.print("offset retrieved: ");
  Serial.println(weightOffset);

  //If eeprom isn't initialized and has an 
  // unreasonable weight/offset, default to 36g/1.5g
  if( (goalWeight < 10) || (goalWeight > 200) ){
    goalWeight = 36;
    Serial.print("Goal Weight set to: ");
    Serial.println(goalWeight);
  }
  if(weightOffset > MAX_OFFSET){
    weightOffset = 1.5;
    Serial.print("Offset set to: ");
    Serial.println(weightOffset);
  }
  
  // initialize the GPIO hardware
  pinMode(in, INPUT_PULLUP);
  pinMode(OUT, OUTPUT);
  pinMode(LED_RED, OUTPUT);
  pinMode(LED_GREEN, OUTPUT);
  pinMode(LED_BLUE, OUTPUT);
  setColor(OFF);

  // initialize the BLE hardware
  BLE.begin();
  BLE.setLocalName("shotStopper");
  Serial.print("controller ACL buffers: "); Serial.println(HCI.aclPacketsMax());
  BLE.setEventHandler(BLEConnected, onBleConnected);
  BLE.setEventHandler(BLEDisconnected, onBleDisconnected);
  BLE.setAdvertisedService(weightService);
  weightService.addCharacteristic(weightCharacteristic);
  weightService.addCharacteristic(statusCharacteristic);
  weightService.addCharacteristic(timeCharacteristic);
  weightService.addCharacteristic(yieldCharacteristic);
  weightService.addCharacteristic(linkCharacteristic);
  weightService.addCharacteristic(manualCharacteristic);
  weightService.addCharacteristic(commandCharacteristic);
  weightService.addCharacteristic(runCharacteristic);
  weightService.addCharacteristic(curveCharacteristic);
  updateSetup(weightService);  // 0xFF19, Improv service, advertising (replaces the one set above)
  BLE.addService(weightService);
  weightCharacteristic.writeValue(goalWeight);
  statusCharacteristic.writeValue((uint8_t)ST_IDLE);
  timeCharacteristic.writeValue((uint16_t)0);
  yieldCharacteristic.writeValue((uint16_t)0);
  linkCharacteristic.writeValue((uint8_t)0);
  manualCharacteristic.writeValue((uint8_t)0);
  uint8_t run0[7] = {0};
  runCharacteristic.writeValue(run0, 7);
  BLE.advertise();
  Serial.println("Bluetooth® device active, waiting for connections...");
}

void loop() {
  if(readvertise){  // stay visible for a second client
    readvertise = false;
    if(bleClients < MAX_BLE_CLIENTS) BLE.advertise();
  }

  if(manualCharacteristic.written()){
    uint8_t v = manualCharacteristic.value();
    if(v > 1) manualCharacteristic.writeValue((uint8_t)0);
    manualWrittenDuringShot = shot.brewing;
    Serial.print("manual next shot: ");
    Serial.println(v == 1 ? "on" : "off");
  }

  remote_task();  // before the scale part, so flushes and backflushes run without a scale
  updateLoop();   // Wi-Fi setup, update status; aborts a running update check if the machine is used

  // Attempt to connect to scale every 1 seconds
  if(!scale.isConnected() & millis() - lastConnectAttempt >= 1000){
      lastConnectAttempt = millis();
      setColor(RED);
      setLink(0);
      if(yieldDue_s){            // scale gone before the drip measurement
        yieldDue_s = 0;
        curveEnd();
        yieldCharacteristic.writeValue((uint16_t)0xFFFF);
        setStatus(ST_COMPLETED);
      }
      // Stop first: init() can take a second or two (scan, connect), and the machine must not
      // run on unweighed meanwhile.
      if(shot.brewing){
        shot.brewing = false;
        shot.end = ENDTYPE::DISCONNECT;
        setBrewingState(false);
      }
      scale.init(); 
      currentWeight = 0;
      if(scale.isConnected()){
        setColor(YELLOW);
        setLink(LINK_SCALE);  // ready only once a weight arrives (scaleConnected_task)
      }
      BLE.poll();  // keep serving apps while the scale is away
  }
  else if(scale.isConnected()){
    scaleConnected_task();
  }
  else{
    BLE.poll();  // between connection attempts (they run once per second)
  }
}

void setBrewingState(bool brewing){
  if(brewing){
    Serial.println("shot started");
    offsetCheckPending = false;   // a new shot discards any pending offset check
    shot.start_timestamp_s = seconds_f();
    shot.shotTimer = 0;
    shot.datapoints = 0;
    shot.manual = (manualCharacteristic.value() == 1);
    manualWrittenDuringShot = false;
    if(shot.manual) Serial.println("manual shot");
    if (CAN_TARE_START_TIMER && AUTOTARE) {
      scale.tareStartTimer();
    } else {
      scale.resetTimer();
      scale.startTimer();
      if(AUTOTARE){
        scale.tare();
      }
    }
    Serial.println("Weight Timer End");
    yieldDue_s = 0;
    curve.on = true; curve.pending = false; curve.seq = 0; curve.dropped = 0;
    curve.start_s = shot.start_timestamp_s;
    setStatus(ST_BREWING);
  }else{
    Serial.print("ShotEnded by ");
    switch (shot.end) {
      case ENDTYPE::TIME:
        Serial.println("time");
        break;
      case ENDTYPE::WEIGHT:
        Serial.println("weight");
        break;
      case ENDTYPE::BUTTON:
        Serial.println("button");
        break;
      case ENDTYPE::DISCONNECT:
        Serial.println("disconnect");
        break;
      case ENDTYPE::UNDEF:
        Serial.println("undef");
        break;
      case ENDTYPE::REMOTE:
        Serial.println("remote stop");
        break;
    }

    shot.end_s = seconds_f() - shot.start_timestamp_s;
    // Only a shot stopped at the predicted weight says anything about the offset
    offsetCheckPending = (ENDTYPE::WEIGHT == shot.end);
    scale.stopTimer();
    if(!TIMER_ONLY 
    && MOMENTARY 
    && (ENDTYPE::WEIGHT == shot.end || ENDTYPE::TIME == shot.end)){
      //Pulse button to stop brewing
      digitalWrite(OUT,HIGH);Serial.println("wrote high");
      delay(300);
      digitalWrite(OUT,LOW);Serial.println("wrote low");
      buttonPressed = false;
    }else if(!TIMER_ONLY && !MOMENTARY){
      buttonLatched = false;
      buttonPressed = false;
      Serial.println("Button Unlatched and not pressed");
      digitalWrite(OUT,LOW); Serial.println("wrote low");
    }
    timeCharacteristic.writeValue((uint16_t)(shot.end_s * 10 + 0.5));
    if(shot.manual){
      shot.manual = false;
      if(!manualWrittenDuringShot) manualCharacteristic.writeValue((uint8_t)0);
    }
    setStatus(ST_STOPPED);
    yieldDue_s = seconds_f() + DRIP_DELAY_S;
  } 

  // Reset
  shot.end = ENDTYPE::UNDEF;
}
void calculateEndTime(Shot* s){
  
  // Do not  predict end time if there aren't enough espresso measurements yet
  if( (s->datapoints < N) || (s->weight[s->datapoints-1] < 10) ){
    s->expected_end_s = MAX_SHOT_DURATION_S;
  }
  else{
    //Get line of best fit (y=mx+b) from the last 10 measurements 
    float sumXY = 0, sumX = 0, sumY = 0, sumSquaredX = 0, m = 0, b = 0, meanX = 0, meanY = 0;

    for(int i = s->datapoints - N; i < s->datapoints; i++){
      sumXY+=s->time_s[i]*s->weight[i];
      sumX+=s->time_s[i];
      sumY+=s->weight[i];
      sumSquaredX += ( s->time_s[i] * s->time_s[i] );
    }

    m = (N*sumXY-sumX*sumY) / (N*sumSquaredX-(sumX*sumX));
    meanX = sumX/N;
    meanY = sumY/N;
    b = meanY-m*meanX;

    //Calculate time at which goal weight will be reached (x = (y-b)/m)
    // if M is negative (which can happen during a blooming shot when the flow stops) assume max duration (issue #29)
    s->expected_end_s = (m < 0) ? MAX_SHOT_DURATION_S : (goalWeight - weightOffset - b)/m;
  }
}

float seconds_f(){
  return millis()/1000.0;
}

void setColor(int rgb[3]){
  analogWrite(LED_RED,   255-rgb[0] );
  analogWrite(LED_GREEN, 255-rgb[1] );
  analogWrite(LED_BLUE,  255-rgb[2] );
  currentColor[0] = rgb[0];
  currentColor[1] = rgb[1];
  currentColor[2] = rgb[2];
}

void scaleConnected_task(){
  // Check for setpoint updates
  BLE.poll();
  if (weightCharacteristic.written()) {
    Serial.print("goal weight updated from ");
    Serial.print(goalWeight);
    Serial.print(" to ");
    goalWeight = weightCharacteristic.value();
    Serial.println(goalWeight);
    EEPROM.write(WEIGHT_ADDR, goalWeight); //1 byte, 0-255
    EEPROM.commit();
  }

  // Send a heartbeat message to the scale periodically to maintain connection
  if(scale.heartbeatRequired()){
    scale.heartbeat();
  }

  // always call newWeightAvailable to actually receive the datapoint from the scale,
  // otherwise getWeight() will return stale data
  if(scale.newWeightAvailable()){
    currentWeight = scale.getWeight();
    if(!TIMER_ONLY) setLink(LINK_SCALE | LINK_READY);  // weights flow: auto stop can work

    Serial.print(currentWeight);

    if(!shot.brewing){
      setColor(GREEN);
    }

    // update shot trajectory
    if(shot.brewing && !TIMER_ONLY){
      shot.shotTimer = seconds_f()-shot.start_timestamp_s;
      if(shot.datapoints < MAX_DATAPOINTS){  // keep timing even if the arrays are full
        shot.time_s[shot.datapoints] = shot.shotTimer;
        shot.weight[shot.datapoints] = currentWeight;
        shot.datapoints++;
      }

      Serial.print(" ");
      Serial.print(shot.shotTimer);

      //get the likely end time of the shot
      calculateEndTime(&shot);
      Serial.print(" ");
      Serial.print(shot.expected_end_s);
    }
    Serial.println();
    if(curve.on) curveSample();
  }

  if(!hubOwnsMachine()){  // the paddle code below is skipped while the hub owns the run
  // Read button every period
  if(millis() > (lastButtonRead_ms + BUTTON_READ_PERIOD_MS) ){
    lastButtonRead_ms = millis();

    //push back for new entry
    for(int i = BUTTON_STATE_ARRAY_LENGTH - 2;i>=0;i--){
      buttonArr[i+1] = buttonArr[i];
    }
    buttonArr[0] = !digitalRead(in); //Active Low

    //only return 1 if contains 1
    // Also assume the button is off for a few milliseconds
    // after the shot is done, there can be residual noise
    // from the reed switch
    newButtonState = 0;
    for(int i=0; i<BUTTON_STATE_ARRAY_LENGTH; i++){
      if(buttonArr[i]){
        newButtonState = 1;          
      }
      //Serial.print(buttonArr[i]);
    }
    //Serial.println();

    //The reed switch measurements require a small amount of delay for accuracy.
    //  if the shot just stopped, assume that the reed switch should read "open" for the first 0.5s
    if(REEDSWITCH && !shot.brewing && seconds_f() < (shot.start_timestamp_s + shot.end_s + 1)){
      //Serial.println("force reedSwitch Off");
      newButtonState = 0;
    }
  }

  // SHOT INITIATION EVENTS --------------------------------
  
  //button just pressed (and released)
  if(newButtonState && buttonPressed == false ){
    Serial.println("ButtonPressed");
    buttonPressed = true;
    if(!MOMENTARY || REEDSWITCH){
      shot.brewing = true;
      setBrewingState(shot.brewing);
    }
  }
    
  // button held. Take over for the rest of the shot.
  else if(!TIMER_ONLY
  && !MOMENTARY 
  && shot.brewing 
  && !shot.manual
  && !buttonLatched 
  && (shot.shotTimer > MIN_SHOT_DURATION_S) 
  ){
    buttonLatched = true;
    Serial.println("Button Latched");
    digitalWrite(OUT,HIGH); Serial.println("wrote high");
    // Get the scale to beep to inform user.
    if(AUTOTARE){
      scale.beep();
    }
    setStatus(ST_LATCHED);
  }

  // SHOT COMPLETION EVENTS --------------------------------

  //button released
  else if(!buttonLatched 
  && !newButtonState 
  && buttonPressed == true 
  ){
    Serial.println("Button Released");
    buttonPressed = false;
    shot.brewing = !shot.brewing;
    if(!shot.brewing){
      shot.end = ENDTYPE::BUTTON;
    }
    setBrewingState(shot.brewing);
  }
    
  //Max duration reached
  else if(!TIMER_ONLY 
  && shot.brewing 
  && !shot.manual
  && shot.shotTimer > MAX_SHOT_DURATION_S ){
    shot.brewing = false;
    Serial.println("Max brew duration reached");
    shot.end = ENDTYPE::TIME;
    setBrewingState(shot.brewing);
  }
  } // !hubOwnsMachine()

  //Blink LED while brewing
  if(shot.brewing){
    setColor( (millis()/1000)%2 ? GREEN : BLUE );
  }

  //End shot
  if(!TIMER_ONLY 
  && shot.brewing 
  && !shot.manual
  && shot.shotTimer >= shot.expected_end_s
  && shot.shotTimer >  MIN_SHOT_DURATION_S
  ){
    Serial.println("weight achieved");
    shot.brewing = false;
    shot.end = ENDTYPE::WEIGHT;
    setBrewingState(shot.brewing); 
  }

  // After the stop decision above, so a curve notify never comes before it
  if(curve.pending) curveSend();

  // Final yield for telemetry, DRIP_DELAY_S after every shot end
  if(yieldDue_s && seconds_f() > yieldDue_s){
    yieldDue_s = 0;
    curveEnd();
    float y = currentWeight < 0 ? 0 : currentWeight;
    yieldCharacteristic.writeValue((uint16_t)(y * 10 + 0.5));
    setStatus(ST_COMPLETED);
  }

  // SHOT ANALYSIS  --------------------------------

  //Detect error of shot
  if(!TIMER_ONLY
  && offsetCheckPending
  && !shot.brewing
  && currentWeight >= (goalWeight - weightOffset)
  && seconds_f() > shot.start_timestamp_s + shot.end_s + DRIP_DELAY_S){
    offsetCheckPending = false;
    shot.start_timestamp_s = 0;
    shot.end_s = 0;

    Serial.print("I detected a final weight of ");
    Serial.print(currentWeight);
    Serial.print("g. The goal was ");
    Serial.print(goalWeight);
    Serial.print("g with a negative offset of ");
    Serial.print(weightOffset);

    if( abs(currentWeight - goalWeight + weightOffset) > MAX_OFFSET ){
      Serial.print("g. Error assumed. Offset unchanged. ");
    }
    else{
      Serial.print("g. Next time I'll create an offset of ");
      weightOffset += currentWeight - goalWeight;
      Serial.print(weightOffset);

      // 1 byte in 0.1 g steps: round instead of truncating, and keep it in range
      // (a negative float converted to uint8_t would be undefined behaviour)
      EEPROM.write(OFFSET_ADDR, (uint8_t)constrain(lroundf(weightOffset*10), 0, MAX_OFFSET*10));
      EEPROM.commit();
    }
    Serial.println();
  }
}

// WEIGHT CURVE --------------------------------------------------------------
void curveSample(){
  float t = shot.brewing ? shot.shotTimer : seconds_f() - curve.start_s;
  uint16_t tq = (uint16_t)constrain(lroundf(t * 10), 0, 0xFFFF);
  int16_t wq = (int16_t)constrain(lroundf(currentWeight * 10), -32768, 32767);
  uint16_t seq = curve.seq++;
  memcpy(&curve.v[0], &seq, 2);  // the ESP32 is little-endian, like the characteristic
  memcpy(&curve.v[2], &tq, 2);
  memcpy(&curve.v[4], &wq, 2);
  if(curve.pending) curve.dropped++;  // the last one was never sent (cannot happen today)
  curve.pending = true;
}

void curveSend(){
  curve.pending = false;
  if(!curveCharacteristic.subscribed()) return;
  // Keep half the controller's buffers for everything else: sendAclPkt() would wait for one
  if(HCI.aclPacketsFree() > HCI.aclPacketsMax() / 2) curveCharacteristic.writeValue(curve.v, 6);
  else curve.dropped++;
}

void curveEnd(){
  if(!curve.on) return;
  curve.on = false;
  curve.pending = false;
  Serial.print("curve: "); Serial.print(curve.seq); Serial.print(" samples, ");
  Serial.print(curve.dropped); Serial.println(" dropped");
}

// REMOTE RUNS ---------------------------------------------------------------
void refuse(uint8_t why){
  lastRefusal = why;
  Serial.print("remote command refused: ");
  Serial.println(why);
}

void endRemote(){
  digitalWrite(OUT, LOW); Serial.println("wrote low");
  Serial.println("remote run ended");
  remote.kind = 0;
  remote.phase = PH_IDLE;
  remote.cycle = remote.cycles = 0;
  remote.hold = true;               // paddle logic waits until the input reads open
  remote.paddleOn_ms = remote.holdSince_ms = millis();
}

void handleCommand(){
  uint8_t c[CMD_LEN] = {0};
  int len = commandCharacteristic.valueLength();
  memcpy(c, commandCharacteristic.value(), min(len, CMD_LEN));
  uint8_t op = c[0], a = c[1], b = c[2], n = c[3];
  commandSeq++;
  Serial.print("remote command "); Serial.print(op); Serial.print(" ");
  Serial.print(a); Serial.print(" "); Serial.print(b); Serial.print(" "); Serial.println(n);

  if(op == OP_STOP && len >= 1){    // stopping is always allowed, whatever the length
    lastRefusal = RF_NONE;
    if(remote.kind == OP_SHOT && shot.brewing){
      shot.brewing = false;
      shot.end = ENDTYPE::REMOTE;
      setBrewingState(shot.brewing);
    }
    if(remote.kind) endRemote();    // stops hub runs only, never a paddle run
    return;
  }
  bool timed = (op == OP_FLUSH || op == OP_DETERGENT || op == OP_WATER);
  bool argsOk = (len == CMD_LEN) && !MOMENTARY && !REEDSWITCH  // OUT across a latching switch only
    && (op == OP_SHOT || (timed && a >= 1 && a <= REMOTE_MAX_ON_S
        && (op == OP_FLUSH || (b >= 1 && b <= REMOTE_MAX_OFF_S && n >= 1 && n <= REMOTE_MAX_CYCLES))));
  if(!argsOk)                        { refuse(RF_BAD_ARGS);  return; }
  if(remote.kind || shot.brewing)   { refuse(RF_BUSY);      return; }
  if(paddleOn())                     { refuse(RF_PADDLE_ON); return; }
  if(remote.hold)                    { refuse(RF_BUSY);      return; }

  if(op == OP_SHOT){                 // through the normal shot code: weight, max time or scale loss end it
    // A weight in the last second, not just a connection: a link that went quiet would end the
    // shot a few seconds in, once its timeout notices.
    if(!scale.isConnected() || (linkCharacteristic.value() & LINK_READY) == 0
       || !scale.weightFresh(SCALE_FRESH_MS)){ refuse(RF_NO_SCALE); return; }
    if(manualCharacteristic.value() == 1){ refuse(RF_MANUAL); return; }
    lastRefusal = RF_NONE;
    remote.kind = OP_SHOT;
    remote.phase = PH_ON;
    remote.paddleWasOn = false;
    Serial.println("remote shot");
    digitalWrite(OUT, HIGH); Serial.println("wrote high");
    buttonLatched = true;            // OUT holds the machine from second 0, so no status 2
    shot.brewing = true;
    setBrewingState(shot.brewing);
    return;
  }

  lastRefusal = RF_NONE;
  remote.kind = op;
  remote.on_s = a;
  remote.off_s = (op == OP_FLUSH) ? 0 : b;
  remote.cycles = (op == OP_FLUSH) ? 1 : n;
  remote.cycle = 1;
  remote.phase = PH_ON;
  remote.phaseEnd_ms = millis() + remote.on_s * 1000UL;
  remote.paddleWasOn = false;
  Serial.print("remote run "); Serial.println(op);
  digitalWrite(OUT, HIGH); Serial.println("wrote high");
}

// Timed phases from millis(). A phase may end late by however long loop() was blocked
// (a scale scan or connect), never early.
void nextPhase(){
  if(remote.phase == PH_ON){
    digitalWrite(OUT, LOW); Serial.println("wrote low");
    if(remote.cycle >= remote.cycles){ endRemote(); return; }
    remote.phase = PH_PAUSE;
    remote.phaseEnd_ms = millis() + remote.off_s * 1000UL;
  }else{
    remote.cycle++;
    remote.phase = PH_ON;
    remote.phaseEnd_ms = millis() + remote.on_s * 1000UL;
    digitalWrite(OUT, HIGH); Serial.println("wrote high");
  }
}

void publishRun(){
  uint8_t v[7] = {SRC_NONE, 0, PH_IDLE, 0, 0, lastRefusal, commandSeq};
  if(remote.kind){
    v[0] = SRC_HUB; v[1] = remote.kind; v[2] = remote.phase; v[3] = remote.cycle; v[4] = remote.cycles;
  }else if(shot.brewing){                 // a run the paddle started (scale connected):
    v[0] = SRC_PADDLE; v[2] = PH_ON;      // kind 0 until it latches (status 2), so a flush
    if(buttonLatched) v[1] = OP_SHOT;     // under 3 s never shows as a shot
  }else if(remote.hold && remote.paddleWasOn  // paddle left on after a hub run: the Micra brews on it
        && millis() - remote.holdSince_ms >= PADDLE_OPEN_MS){ // (not just IN settling after OUT)
    v[0] = SRC_PADDLE; v[2] = PH_ON;
  }
  if(memcmp(v, runCharacteristic.value(), sizeof(v))) runCharacteristic.writeValue(v, sizeof(v));
}

void remote_task(){
  if(commandCharacteristic.written()) handleCommand();

  if(remote.kind && remote.kind != OP_SHOT && (long)(millis() - remote.phaseEnd_ms) >= 0){
    nextPhase();
  }

  if(remote.kind == OP_SHOT){
    if(!shot.brewing){                     // ended by weight or by losing the scale
      endRemote();
    }else if(seconds_f() - shot.start_timestamp_s > MAX_SHOT_DURATION_S){
      // The paddle code's max-time stop is skipped for hub shots, and it only advances with
      // scale samples; this one runs on the clock, so a hub shot always ends.
      Serial.println("Max brew duration reached");
      shot.brewing = false;
      shot.end = ENDTYPE::TIME;
      setBrewingState(shot.brewing);
      endRemote();
    }
  }

  if(hubOwnsMachine()){
    bool p = paddleOn();
    if(p != remote.paddleWasOn){          // logged so a bench test can tell whether IN follows OUT
      remote.paddleWasOn = p;
      Serial.print("paddle input "); Serial.println(p ? "on" : "open");
    }
    if(remote.hold){
      if(p){
        remote.paddleOn_ms = millis();
      }else if(millis() - remote.paddleOn_ms >= PADDLE_OPEN_MS){
        remote.hold = false;              // hand back to the paddle with a clean debounce history
        memset(buttonArr, 0, sizeof(buttonArr));
        newButtonState = 0;
        Serial.println("paddle logic resumed");
      }
    }
  }

  publishRun();
}
