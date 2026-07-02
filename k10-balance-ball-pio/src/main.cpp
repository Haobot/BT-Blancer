/**
 * K10 Balance Ball Game (陀螺仪平衡球游戏)
 *
 * Description:
 *   A physics-based balance game for the UNIHIKER K10 board.
 *   Tilt the K10 to roll a ball and guide it into a randomly-moving target hole.
 *   Complete 10 rounds as fast as possible for the best score.
 *
 * Hardware:
 *   UNIHIKER K10 with built-in accelerometer and 240×320 display
 *
 * Framework: Arduino (PlatformIO)
 */

#include "unihiker_k10.h"
#include <Arduino.h>

/* =========================================================================
 * Constants & Configuration
 * ========================================================================= */

// Screen dimensions
static const int SCREEN_W = 240;
static const int SCREEN_H = 320;

// Ball properties
static const int BALL_RADIUS     = 8;
static const uint32_t BALL_COLOR     = 0x00AAFF;  // Bright cyan
static const uint32_t BALL_OUTLINE   = 0x0066CC;

// Hole (target) properties
static const int HOLE_RADIUS     = 18;
static const uint32_t HOLE_COLOR     = 0x444444;  // Dark grey
static const uint32_t HOLE_RIM       = 0x222222;
static const uint32_t HOLE_HIT_COLOR = 0x00FF00;  // Green flash on hit

// Background
static const uint32_t BG_COLOR       = 0xF5F5F5;  // Off-white

// UI colors
static const uint32_t TEXT_COLOR     = 0x333333;
static const uint32_t TITLE_COLOR    = 0x0066CC;
static const uint32_t SCORE_COLOR    = 0x009900;

// Gameplay
static const int TOTAL_ROUNDS    = 10;
static const int HOLE_MOVE_INTERVAL = 600;   // ms between hole random-walk steps
static const int HIT_FLASH_MS    = 400;       // ms of green flash on successful hit

// Physics — accelerometer sensitivity divisor
static const float ACCEL_SCALE = 3.5f;  // Direct position mapping divisor (as in K10 official example)
static const float SMOOTHING  = 0.25f;  // Lower = smoother/slower response

/* =========================================================================
 * Global State
 * ========================================================================= */

UNIHIKER_K10 k10;

// --- Ball position (float for smooth movement) ---
static float ballX = 120.0f;
static float ballY = 280.0f;

// --- Hole position ---
static float holeX = 120.0f;
static float holeY = 60.0f;

// --- Game state machine ---
enum GameState : uint8_t {
  STATE_TITLE    = 0,
  STATE_PLAYING  = 1,
  STATE_HIT      = 2,
  STATE_GAMEOVER = 3
};
static GameState gameState = STATE_TITLE;

// --- Round & scoring ---
static int   currentRound  = 1;
static int   totalTimeSec  = 0;    // cumulative seconds across all rounds
static float roundStartMs  = 0.0f; // millis() when current round started
static float gameStartMs   = 0.0f; // millis() when first round started

// --- Hit flash timer ---
static float hitFlashStart = 0.0f;

// --- Hole animation timer ---
static float lastHoleMove  = 0.0f;

// --- Button debounce ---
static bool  lastButtonAState = false;

// --- Partial-redraw tracking (avoid full-screen clear flicker) ---
static int   lastBallX   = -1;
static int   lastBallY   = -1;
static int   lastHoleX   = -1;
static int   lastHoleY   = -1;

// --- HUD erase bar height ---
static const int HUD_BAR_H = 30;

/* =========================================================================
 * Forward declarations
 * ========================================================================= */

static void enterTitle();
static void startGame();
static void startRound();
static void nextRound();
static void updatePlaying();
static void drawScene();
static void drawBall();
static void drawHole();
static void drawHUD();
static void drawTitleScreen();
static void drawGameOverScreen();
static bool checkBallInHole();
static void randomizeHolePosition();
static void constrainBallWithinScreen();
static uint32_t rgb(uint8_t r, uint8_t g, uint8_t b);

/* =========================================================================
 * Setup & Loop
 * ========================================================================= */

void setup() {
  k10.begin();
  k10.initScreen(2);       // orientation 2
  k10.creatCanvas();
  k10.setScreenBackground(BG_COLOR);

  // Seed random from unconnected analog pin (ESP32 workaround: use noise)
  randomSeed(analogRead(0) ^ micros());

  enterTitle();
}

void loop() {
  // --- Read button state for start/restart ---
  bool btnA = k10.buttonA->isPressed();

  switch (gameState) {

    /* ----- TITLE SCREEN ----- */
    case STATE_TITLE:
      // Button A ? start the game
      if (btnA && !lastButtonAState) {
        startGame();
      }
      break;

    /* ----- ACTIVE PLAY ----- */
    case STATE_PLAYING:
      updatePlaying();

      // Check if ball entered the hole
      if (checkBallInHole()) {
        // Enter hit-flash state
        gameState = STATE_HIT;
        hitFlashStart = (float)millis();
      }
      break;

    /* ----- HIT FLASH (brief celebration before next round) ----- */
    case STATE_HIT:
      // Show green flash
      drawScene();
      // Overlay green circle at hole position
      k10.canvas->canvasCircle((int)holeX, (int)holeY, HOLE_RADIUS + 4,
                                HOLE_HIT_COLOR, HOLE_HIT_COLOR, true);
      k10.canvas->updateCanvas();

      if (((float)millis()) - hitFlashStart >= HIT_FLASH_MS) {
        // Advance to next round
        if (currentRound >= TOTAL_ROUNDS) {
          // Game over
          totalTimeSec += (int)(((float)millis() - roundStartMs) / 1000.0f);
          gameState = STATE_GAMEOVER;
          drawGameOverScreen();
        } else {
          nextRound();
        }
      }
      break;

    /* ----- GAME OVER ----- */
    case STATE_GAMEOVER:
      // Button A ? restart
      if (btnA && !lastButtonAState) {
        enterTitle();
      }
      break;
  }

  lastButtonAState = btnA;
  delay(16);  // ~60 fps
}

/* =========================================================================
 * Scene Drawing — Partial-Redraw (no full-screen clear, avoids flicker)
 * ========================================================================= */

static void drawScene() {
  // --- 1. Erase old ball position (draw background circle over it) ---
  if (lastBallX >= 0) {
    k10.canvas->canvasCircle(lastBallX, lastBallY, BALL_RADIUS + 2,
                              BG_COLOR, BG_COLOR, true);
  }

  // --- 2. Erase old hole position if it moved ---
  int hx = (int)holeX;
  int hy = (int)holeY;
  if (lastHoleX >= 0 && (lastHoleX != hx || lastHoleY != hy)) {
    k10.canvas->canvasCircle(lastHoleX, lastHoleY, HOLE_RADIUS + 4,
                              BG_COLOR, BG_COLOR, true);
  }

  // --- 3. Refresh HUD area (erase old text, redraw new) ---
  k10.canvas->canvasRectangle(0, 0, SCREEN_W, HUD_BAR_H,
                               BG_COLOR, BG_COLOR, true);
  drawHUD();

  // --- 4. Draw hole ---
  drawHole();
  lastHoleX = hx;
  lastHoleY = hy;

  // --- 5. Draw ball LAST so it's visible on top of HUD area ---
  drawBall();
  lastBallX = (int)ballX;
  lastBallY = (int)ballY;
}

/* =========================================================================
 * Game State Transitions
 * ========================================================================= */

static void enterTitle() {
  gameState = STATE_TITLE;
  currentRound = 1;
  totalTimeSec = 0;

  k10.canvas->canvasClear();
  k10.setScreenBackground(BG_COLOR);
  drawTitleScreen();
}

static void startGame() {
  gameStartMs = (float)millis();
  currentRound = 1;
  totalTimeSec = 0;
  startRound();
}

static void startRound() {
  roundStartMs = (float)millis();
  lastHoleMove = roundStartMs;

  // Reset ball near bottom-centre
  ballX = (float)SCREEN_W / 2.0f;
  ballY = (float)(SCREEN_H - 40);

  // Full clear for new round (acceptable as page transition)
  k10.canvas->canvasClear();
  k10.setScreenBackground(BG_COLOR);

  // Reset partial-redraw tracking
  lastBallX = -1;
  lastBallY = -1;
  lastHoleX = -1;
  lastHoleY = -1;

  // Place hole at random position (avoid edges)
  randomizeHolePosition();

  gameState = STATE_PLAYING;
}

static void nextRound() {
  // Accumulate time for the round just completed
  totalTimeSec += (int)(((float)millis() - roundStartMs) / 1000.0f);
  currentRound++;
  startRound();
}

/* =========================================================================
 * Physics & Update
 * ========================================================================= */

static void updatePlaying() {
  // --- 1. Read accelerometer and map to target position ---
  // K10 accelerometer works best as a direct position indicator (tilt sensor),
  // not as a velocity. Official example: center + raw/scale.
  int rawX = k10.getAccelerometerX();
  int rawY = k10.getAccelerometerY();

  // Compute target position from tilt (negate both axes for natural feel)
  float targetX = ((float)SCREEN_W / 2.0f) - ((float)rawX / ACCEL_SCALE);
  float targetY = ((float)SCREEN_H / 2.0f) + ((float)rawY / ACCEL_SCALE);

  // --- 2. Smoothly move ball toward target (avoids jitter & overshoot) ---
  ballX += (targetX - ballX) * SMOOTHING;
  ballY += (targetY - ballY) * SMOOTHING;

  // --- 3. Constrain within screen ---
  constrainBallWithinScreen();

  // --- 4. Animate hole — random walk every HOLE_MOVE_INTERVAL ms ---
  float now = (float)millis();
  if (now - lastHoleMove >= HOLE_MOVE_INTERVAL) {
    lastHoleMove = now;

    // Random step of -8..+8 pixels
    float stepX = (float)(random(-8, 9));
    float stepY = (float)(random(-8, 9));

    holeX += stepX;
    holeY += stepY;

    // Keep hole fully on screen
    if (holeX < HOLE_RADIUS)      holeX = (float)HOLE_RADIUS;
    if (holeX > SCREEN_W - HOLE_RADIUS) holeX = (float)(SCREEN_W - HOLE_RADIUS);
    if (holeY < HOLE_RADIUS)      holeY = (float)HOLE_RADIUS;
    if (holeY > SCREEN_H - HOLE_RADIUS) holeY = (float)(SCREEN_H - HOLE_RADIUS);
  }

  // --- 5. Redraw ---
  drawScene();
  k10.canvas->updateCanvas();
}

static void constrainBallWithinScreen() {
  if (ballX < BALL_RADIUS) {
    ballX = (float)BALL_RADIUS;
  } else if (ballX > SCREEN_W - BALL_RADIUS) {
    ballX = (float)(SCREEN_W - BALL_RADIUS);
  }

  if (ballY < BALL_RADIUS) {
    ballY = (float)BALL_RADIUS;
  } else if (ballY > SCREEN_H - BALL_RADIUS) {
    ballY = (float)(SCREEN_H - BALL_RADIUS);
  }
}

static bool checkBallInHole() {
  float distX = ballX - holeX;
  float distY = ballY - holeY;
  float distSq = distX * distX + distY * distY;
  float catchRadius = (float)(HOLE_RADIUS - BALL_RADIUS + 2);
  return distSq <= (catchRadius * catchRadius);
}

/* =========================================================================
 * Drawing Primitives
 * ========================================================================= */

static void drawBall() {
  int bx = (int)ballX;
  int by = (int)ballY;

  // Outer glow / shadow
  k10.canvas->canvasCircle(bx + 1, by + 1, BALL_RADIUS + 1,
                            0xCCCCCC, 0xCCCCCC, true);
  // Ball fill
  k10.canvas->canvasCircle(bx, by, BALL_RADIUS,
                            BALL_OUTLINE, BALL_COLOR, true);
  // Highlight (small white dot for 3D effect)
  k10.canvas->canvasCircle(bx - 2, by - 2, 3,
                            0xFFFFFF, 0xFFFFFF, true);
}

static void drawHole() {
  int hx = (int)holeX;
  int hy = (int)holeY;

  // Hole outer rim (darker) — gives depth perception
  k10.canvas->canvasCircle(hx, hy, HOLE_RADIUS + 2,
                            HOLE_RIM, HOLE_RIM, true);
  // Hole inner (dark pit)
  k10.canvas->canvasCircle(hx, hy, HOLE_RADIUS,
                            HOLE_COLOR, HOLE_COLOR, true);
  // Inner shadow (small dark centre)
  k10.canvas->canvasCircle(hx, hy, HOLE_RADIUS - 6,
                            0x333333, 0x333333, true);
}

static void drawHUD() {
  // Round indicator
  char roundBuf[24];
  snprintf(roundBuf, sizeof(roundBuf), "Round %d/%d", currentRound, TOTAL_ROUNDS);
  k10.canvas->canvasText(String(roundBuf), 1, TITLE_COLOR);

  // Elapsed time for current round
  float elapsed = ((float)millis() - roundStartMs) / 1000.0f;
  char timeBuf[16];
  snprintf(timeBuf, sizeof(timeBuf), "%.1fs", (double)elapsed);
  k10.canvas->canvasText(String(timeBuf), 2, SCORE_COLOR);

  // Total elapsed time
  int totalElapsed = totalTimeSec + (int)elapsed;
  char totalBuf[20];
  snprintf(totalBuf, sizeof(totalBuf), "Total: %ds", totalElapsed);
  k10.canvas->canvasText(String(totalBuf), 3, TEXT_COLOR);
}

/* =========================================================================
 * Screen: Title
 * ========================================================================= */

static void drawTitleScreen() {
  k10.canvas->canvasText("=== Balance Ball ===", 2, TITLE_COLOR);
  k10.canvas->canvasText("Tilt K10 to roll ball", 4, TEXT_COLOR);
  k10.canvas->canvasText("Guide it into the hole!", 5, TEXT_COLOR);
  k10.canvas->canvasText(String("Complete ") + String(TOTAL_ROUNDS) + " rounds", 6, TEXT_COLOR);
  k10.canvas->canvasText("as fast as you can!", 7, TEXT_COLOR);

  // Decorative ball
  k10.canvas->canvasCircle(120, 200, BALL_RADIUS, BALL_OUTLINE, BALL_COLOR, true);
  k10.canvas->canvasCircle(120, 200, 3, 0xFFFFFF, 0xFFFFFF, true);

  // Instruction
  k10.canvas->canvasText("Press [A] to Start", 8, SCORE_COLOR);
  k10.canvas->updateCanvas();
}

/* =========================================================================
 * Screen: Game Over
 * ========================================================================= */

static void drawGameOverScreen() {
  k10.canvas->canvasClear();
  k10.setScreenBackground(BG_COLOR);

  k10.canvas->canvasText("=== Game Over! ===", 2, TITLE_COLOR);

  char totalBuf[24];
  snprintf(totalBuf, sizeof(totalBuf), "Total Time: %ds", totalTimeSec);
  k10.canvas->canvasText(String(totalBuf), 4, SCORE_COLOR);

  float avg = (float)totalTimeSec / (float)TOTAL_ROUNDS;
  char avgBuf[24];
  snprintf(avgBuf, sizeof(avgBuf), "Avg: %.1fs/round", (double)avg);
  k10.canvas->canvasText(String(avgBuf), 5, TEXT_COLOR);

  // Performance rank
  const char* rank;
  if (totalTimeSec <= 20)       rank = "Amazing! ★★★★★";
  else if (totalTimeSec <= 35)  rank = "Great job! ★★★★";
  else if (totalTimeSec <= 55)  rank = "Good try! ★★★";
  else if (totalTimeSec <= 80)  rank = "Keep practising! ★★";
  else                          rank = "Try again! ★";

  k10.canvas->canvasText(String(rank), 6, TITLE_COLOR);
  k10.canvas->canvasText("Press [A] to Play Again", 8, SCORE_COLOR);

  k10.canvas->updateCanvas();
}

/* =========================================================================
 * Helpers
 * ========================================================================= */

static void randomizeHolePosition() {
  int minX = HOLE_RADIUS + 5;
  int maxX = SCREEN_W - HOLE_RADIUS - 5;
  int minY = HOLE_RADIUS + 30;
  int maxY = SCREEN_H - HOLE_RADIUS - 10;

  holeX = (float)random(minX, maxX + 1);
  holeY = (float)random(minY, maxY + 1);

  // Ensure hole is not too close to ball (minimum 60px away)
  float distX = holeX - ballX;
  float distY = holeY - ballY;
  float distSq = distX * distX + distY * distY;
  if (distSq < 60.0f * 60.0f) {
    holeX = (float)(SCREEN_W - (int)holeX);
    holeY = (float)(SCREEN_H - (int)holeY);
    if (holeX < minX) holeX = (float)minX;
    if (holeX > maxX) holeX = (float)maxX;
    if (holeY < minY) holeY = (float)minY;
    if (holeY > maxY) holeY = (float)maxY;
  }
}

// Buzzer note: K10 buzzer API (k10.buzz-> or k10.playTone) may vary by SDK version.
// The playTone method is not available in all framework-arduinounihiker builds.
// Skip sound for now — gameplay is unaffected.

static uint32_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
