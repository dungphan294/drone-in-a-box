// ESP32-S3: Linear actuator (BTS7960) + Stepper (L298N), independent
// Limit switch 1: C -> GND, NC -> GPIO9  (stops actuator when moving down)
// Limit switch 2: C -> GND, NC -> GPIO10 (stops stepper when moving forward)
// Limit switch 3: C -> GND, NC -> GPIO11 (stops stepper when moving backward)
// Serial Monitor 115200:
//   U = actuator up, D = actuator down
//   F = stepper forward, B = stepper backward
//   S = stop everything

// ---------- Linear actuator (BTS7960) ----------
#define LIMIT_PIN 9
#define PWM_DOWN  4
#define PWM_UP    5
#define PWM_FREQ  20000
#define PWM_RES   8
#define ACTUATOR_SPEED 200       // 0-255

// ---------- Stepper (L298N) ----------
#define STEPPER_FWD_LIMIT_PIN 10
#define STEPPER_BWD_LIMIT_PIN 11
#define IN1 15
#define IN2 16
#define IN3 17
#define IN4 18
#define STEPPER_SPEED 200        // 0-255 (0 = no movement, 255 = fastest)
#define SLOWEST_DELAY_US 20000
#define FASTEST_DELAY_US 1500

#define STEPPER_FORWARD  -1
#define STEPPER_BACKWARD  1

// ---------- Actuator variables ----------
enum Direction { STOPPED, UP, DOWN };
Direction dir = STOPPED;
volatile bool limitHit = false;

// ---------- Stepper variables ----------
int stepperDir = 0;
int stepIndex = 0;
unsigned long stepDelayUs;
unsigned long lastStepTime = 0;
volatile bool fwdLimitHit = false;
volatile bool bwdLimitHit = false;

const uint8_t stepSeq[4][4] = {
  {1, 0, 1, 0},
  {0, 1, 1, 0},
  {0, 1, 0, 1},
  {1, 0, 0, 1}
};

void IRAM_ATTR onLimit()        { limitHit = true; }
void IRAM_ATTR onFwdLimit()     { fwdLimitHit = true; }
void IRAM_ATTR onBwdLimit()     { bwdLimitHit = true; }

// ---------- Actuator functions ----------
void actuatorStop() {
  ledcWrite(PWM_DOWN, 0);
  ledcWrite(PWM_UP, 0);
  dir = STOPPED;
}

void actuatorDown() {
  if (digitalRead(LIMIT_PIN) == HIGH) {
    Serial.println("Blocked: actuator switch is pressed");
    return;
  }
  limitHit = false;
  ledcWrite(PWM_UP, 0);
  ledcWrite(PWM_DOWN, ACTUATOR_SPEED);
  dir = DOWN;
  Serial.println("Actuator DOWN");
}

void actuatorUp() {
  ledcWrite(PWM_DOWN, 0);
  ledcWrite(PWM_UP, ACTUATOR_SPEED);
  dir = UP;
  Serial.println("Actuator UP");
}

// ---------- Stepper functions ----------
void writeStep(int i) {
  digitalWrite(IN1, stepSeq[i][0]);
  digitalWrite(IN2, stepSeq[i][1]);
  digitalWrite(IN3, stepSeq[i][2]);
  digitalWrite(IN4, stepSeq[i][3]);
}

void stepperOff() {
  digitalWrite(IN1, LOW);
  digitalWrite(IN2, LOW);
  digitalWrite(IN3, LOW);
  digitalWrite(IN4, LOW);
  stepperDir = 0;
}

void stepperForward() {
  if (STEPPER_SPEED == 0) return;
  if (digitalRead(STEPPER_FWD_LIMIT_PIN) == HIGH) {
    Serial.println("Blocked: forward switch is pressed");
    return;
  }
  fwdLimitHit = false;
  stepperDir = STEPPER_FORWARD;
  Serial.println("Stepper FORWARD");
}

void stepperBackward() {
  if (STEPPER_SPEED == 0) return;
  if (digitalRead(STEPPER_BWD_LIMIT_PIN) == HIGH) {
    Serial.println("Blocked: backward switch is pressed");
    return;
  }
  bwdLimitHit = false;
  stepperDir = STEPPER_BACKWARD;
  Serial.println("Stepper BACKWARD");
}

void setup() {
  Serial.begin(115200);

  // Actuator
  ledcAttach(PWM_DOWN, PWM_FREQ, PWM_RES);
  ledcAttach(PWM_UP, PWM_FREQ, PWM_RES);
  actuatorStop();
  pinMode(LIMIT_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(LIMIT_PIN), onLimit, RISING);

  // Stepper
  pinMode(IN1, OUTPUT);
  pinMode(IN2, OUTPUT);
  pinMode(IN3, OUTPUT);
  pinMode(IN4, OUTPUT);
  stepperOff();
  stepDelayUs = map(STEPPER_SPEED, 1, 255, SLOWEST_DELAY_US, FASTEST_DELAY_US);

  pinMode(STEPPER_FWD_LIMIT_PIN, INPUT_PULLUP);
  pinMode(STEPPER_BWD_LIMIT_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(STEPPER_FWD_LIMIT_PIN), onFwdLimit, RISING);
  attachInterrupt(digitalPinToInterrupt(STEPPER_BWD_LIMIT_PIN), onBwdLimit, RISING);

  Serial.println("Ready: U/D = actuator, F/B = stepper, S = stop all");
}

void loop() {
  // ----- Actuator: stop when moving down and switch 1 pressed -----
  if (dir == DOWN && (limitHit || digitalRead(LIMIT_PIN) == HIGH)) {
    actuatorStop();
    Serial.println(">>> Actuator switch pressed - actuator STOPPED");
  }
  limitHit = false;

  // ----- Stepper: stop at forward end (switch 2) -----
  if (stepperDir == STEPPER_FORWARD && (fwdLimitHit || digitalRead(STEPPER_FWD_LIMIT_PIN) == HIGH)) {
    stepperOff();
    Serial.println(">>> Forward switch pressed - stepper STOPPED");
  }
  fwdLimitHit = false;

  // ----- Stepper: stop at backward end (switch 3) -----
  if (stepperDir == STEPPER_BACKWARD && (bwdLimitHit || digitalRead(STEPPER_BWD_LIMIT_PIN) == HIGH)) {
    stepperOff();
    Serial.println(">>> Backward switch pressed - stepper STOPPED");
  }
  bwdLimitHit = false;

  // ----- Stepper: take a step when it's time -----
  if (stepperDir != 0 && micros() - lastStepTime >= stepDelayUs) {
    lastStepTime = micros();
    stepIndex = (stepIndex + stepperDir + 4) % 4;
    writeStep(stepIndex);
  }

  // ----- Commands -----
  if (Serial.available()) {
    char c = toupper(Serial.read());
    if (c == 'U') actuatorUp();
    if (c == 'D') actuatorDown();
    if (c == 'F') stepperForward();
    if (c == 'B') stepperBackward();
    if (c == 'S') { actuatorStop(); stepperOff(); Serial.println("All stopped"); }
  }
}