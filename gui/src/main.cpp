#include "raylib.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <string>

// Directories to Classifier. Use the commented directories if building and running from the repo.
#ifdef _WIN32
constexpr const char *CLASSIFIER_EXE   = ".\\classify.exe";       //        "..\\output_folder\\Debug\\classify.exe";
constexpr const char *CANVAS_PNG       = ".\\TEMP.png";           //        "..\\data\\canvas_input.png";   // The data folder must exist
constexpr const char *DEFAULT_WEIGHTS  = ".\\trained.ocrweights"; //        "..\\output\\trained.ocrweights";
#define POPEN  _popen
#define PCLOSE _pclose
#else
constexpr const char *CLASSIFIER_EXE   = "./output_folder/Debug/classify";
constexpr const char *CANVAS_PNG       = "./data/canvas_input.png";
constexpr const char *DEFAULT_WEIGHTS  = "./output/trained.ocrweights";
#define POPEN  popen
#define PCLOSE pclose
#endif

// Raylib Layout
constexpr int SCREEN_W = 940;
constexpr int SCREEN_H = 610;

constexpr int XMAX     = 28;
constexpr int YMAX     = 28;
constexpr int CELL     = 19;
constexpr int CANVAS_X = 38;
constexpr int CANVAS_Y = 34;

using Canvas = std::array<std::array<float, YMAX>, XMAX>;   // 0 = blank, 1 = full

// State Handler
struct AppState {
    Canvas                 canvas{};                 // canvas[XMax][YMax] = {}
    std::array<float, 10>  predictions{};            // 0..1 per digit
    int                    predictedDigit = -1;
    std::string            weightsPath    = DEFAULT_WEIGHTS;
    std::string            classifyError;            // Shown under "Predicted Number" when non-empty

    bool                   retrainOpen   = false;
    std::string            imagePath     = "<Image Location>";
    std::string            headerPath    = "<Header Location>";
    std::string            outputPath    = "<Output Location>";
    std::string            epochText;
    bool                   epochFocused  = false;
    bool                   training      = false;
    float                  trainProgress = 0.0f;
    std::string            statusText    = "Status Here";

    bool                   shouldExit    = false;
};

// Canvas Functions
static void clearCanvas(AppState &s) {
    s.canvas = Canvas{};   // canvas[XMax][YMax] = {}
}

static bool canvasIsEmpty(const Canvas &canvas) {
    for (const auto &col : canvas) {
        for (float v : col) {
            if (v > 0.0f) return false;
        }
    }
    return true;
}

static void stamp(Canvas &canvas, int cx, int cy) {
    if (cx < 0 || cx >= XMAX || cy < 0 || cy >= YMAX) return;
    canvas[cx][cy] = 1.0f;

    constexpr int dx[4] = {1, -1, 0, 0};
    constexpr int dy[4] = {0, 0, 1, -1};
    for (int i = 0; i < 4; i++) { // Soft edges
        int nx = cx + dx[i], ny = cy + dy[i];
        if (nx >= 0 && nx < XMAX && ny >= 0 && ny < YMAX && canvas[nx][ny] < 0.5f) {
            canvas[nx][ny] = 0.5f;
        }
    }
}

static void eraseAt(Canvas &canvas, int cx, int cy) {
    for (int x = cx - 1; x <= cx + 1; x++) {
        for (int y = cy - 1; y <= cy + 1; y++) {
            if (x >= 0 && x < XMAX && y >= 0 && y < YMAX) {
                canvas[x][y] = 0.0f;
            }
        }
    }
}

static bool mouseToCell(Vector2 m, int &cx, int &cy) {
    cx = static_cast<int>(std::floor((m.x - CANVAS_X) / CELL));
    cy = static_cast<int>(std::floor((m.y - CANVAS_Y) / CELL));
    return cx >= 0 && cx < XMAX && cy >= 0 && cy < YMAX;
}

static void strokeLine(Canvas &canvas, int x0, int y0, int x1, int y1, bool erase) { // Fills pixels in between lines
    int steps = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
    if (steps == 0) {
        steps = 1;
    }
    for (int i = 0; i <= steps; i++) {
        int x = x0 + (x1 - x0) * i / steps;
        int y = y0 + (y1 - y0) * i / steps;
        if (erase) {
            eraseAt(canvas, x, y);
        } else {
            stamp(canvas, x, y);
        }
    }
}

static void updateCanvas(AppState &s) {
    static int px = -1, py = -1;
    const bool draw  = IsMouseButtonDown(MOUSE_BUTTON_LEFT);
    const bool erase = IsMouseButtonDown(MOUSE_BUTTON_RIGHT);

    if (!draw && !erase) {
        px = py = -1;
        return;
    }

    int cx, cy;
    if (!mouseToCell(GetMousePosition(), cx, cy)) {
        px = py = -1;
        return;
    }

    if (px < 0) {
        px = cx;
        py = cy;
    }
    strokeLine(s.canvas, px, py, cx, cy, erase && !draw);
    px = cx;
    py = cy;
}

static void drawCanvas(const Canvas &canvas) {
    for (int x = 0; x < XMAX; x++) {
        for (int y = 0; y < YMAX; y++) {
            const unsigned char v = static_cast<unsigned char>(255 - canvas[x][y] * 255);
            DrawRectangle(CANVAS_X + x * CELL, CANVAS_Y + y * CELL, CELL, CELL, Color{v, v, v, 255});
        }
    }
    for (int i = 0; i <= XMAX; i++) {
        DrawLine(CANVAS_X + i * CELL, CANVAS_Y, CANVAS_X + i * CELL, CANVAS_Y + YMAX * CELL, BLACK);
    }
    for (int i = 0; i <= YMAX; i++) {
        DrawLine(CANVAS_X, CANVAS_Y + i * CELL, CANVAS_X + XMAX * CELL, CANVAS_Y + i * CELL, BLACK);
    }
}

// OCR Read-In Functions
static bool exportCanvasPng(const Canvas &canvas, const char *path) { // export canvas to PNG for ocr "classify" exe
    constexpr bool INVERT_FOR_NETWORK = true;

    Image img = GenImageColor(XMAX, YMAX, BLACK);
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_GRAYSCALE);

    unsigned char *px = static_cast<unsigned char *>(img.data);
    for (int y = 0; y < YMAX; y++) {
        for (int x = 0; x < XMAX; x++) {
            float ink = canvas[x][y];   // Canvas is indexed [x][y]
            if (!INVERT_FOR_NETWORK) {
                ink = 1.0f - ink;
            }
            px[y * XMAX + x] = static_cast<unsigned char>(ink * 255.0f + 0.5f);   // Image is row-major
        }
    }

    const bool ok = ExportImage(img, path);
    UnloadImage(img);
    return ok;
}

struct ClassifyResult {
    bool                  ok = false;
    std::array<float, 10> probs{};   // 0..1
    std::string           error;
};

static ClassifyResult runClassifier(std::string exe, std::string png, std::string weights) { // Parses original lines from the OCR
    ClassifyResult result;

    std::string cmd = "\"" + exe + "\" \"" + png + "\" \"" + weights + "\" 2>&1";
    #ifdef _WIN32
        cmd = "\"" + cmd + "\"";   // strips the outermost quotes to wrap the entire command
    #endif

    FILE *pipe = POPEN(cmd.c_str(), "r");
    if (!pipe) {
        result.error = "Could not launch classifier";
        return result;
    }

    char        line[512];
    std::string lastLine;
    int         found = 0;
    while (std::fgets(line, sizeof(line), pipe)) {
        int    digit = -1;
        double percent = 0.0;
        if (std::sscanf(line, "Digit: %d Probability: %lf", &digit, &percent) == 2 && digit >= 0 && digit <= 9) { // Casts to variables
            result.probs[digit] = static_cast<float>(percent / 100.0);
            found++;
        } else if (line[0] != '\n' && line[0] != '\r') {
            lastLine = line;
        }
    }
    const int exitCode = PCLOSE(pipe);

    if (found != 10) {
        while (!lastLine.empty() && (lastLine.back() == '\n' || lastLine.back() == '\r')) {
            lastLine.pop_back();
        }
        if (lastLine.size() > 60) {
            lastLine.resize(60);
        }
        result.error = "Classifier failed (exit " + std::to_string(exitCode) + "): " + lastLine;
        return result;
    }

    result.ok = true;
    return result;
}

static void applyResult(AppState &s, const ClassifyResult &r) {
    if (!r.ok) {
        s.classifyError = r.error;
        std::fprintf(stderr, "%s\n", r.error.c_str());
        return;
    }
    s.classifyError.clear();
    s.predictions    = r.probs;
    s.predictedDigit = static_cast<int>(std::max_element(r.probs.begin(), r.probs.end()) - r.probs.begin());
}

static void resetPredictions(AppState &s) {
    s.predictions.fill(0.0f);
    s.predictedDigit = -1;
    s.classifyError.clear();
}

// Gui Helper Classes
static void drawTextCentered(const std::string &text, Rectangle r, int size, Color c) {
    const int w = MeasureText(text.c_str(), size);
    DrawText(text.c_str(), static_cast<int>(r.x + (r.width - w) / 2),
             static_cast<int>(r.y + (r.height - size) / 2), size, c);
}

static bool button(Rectangle r, const std::string &text, int fontSize) {
    const bool hover   = CheckCollisionPointRec(GetMousePosition(), r);
    const bool pressed = hover && IsMouseButtonDown(MOUSE_BUTTON_LEFT);
    const Color fill   = pressed ? Color{200, 200, 200, 255}
                       : hover   ? Color{235, 235, 235, 255}
                                 : WHITE;
    DrawRectangleRounded(r, 0.25f, 8, fill);
    DrawRectangleRoundedLinesEx(r, 0.25f, 8, 2, BLACK);
    drawTextCentered(text, r, fontSize, BLACK);
    return hover && IsMouseButtonReleased(MOUSE_BUTTON_LEFT);
}

static void drawBoldText(const std::string &text, int x, int y, int size) {
    DrawText(text.c_str(), x, y, size, BLACK);
    DrawText(text.c_str(), x + 1, y, size, BLACK);
}

static void drawPredictionList(const AppState &s) { // Prediction Circles
    constexpr int colX[2] = {614, 767};
    constexpr int rowY[5] = {52, 110, 167, 225, 282};

    for (int d = 0; d < 10; d++) {
        const int cx = colX[d / 5];
        const int cy = rowY[d % 5];
        const Color c = (d == s.predictedDigit) ? RED : BLACK;

        DrawCircleLines(cx, cy, 19, BLACK);
        DrawCircleLines(cx, cy, 18, BLACK);
        drawTextCentered(std::to_string(d), Rectangle{static_cast<float>(cx - 19), static_cast<float>(cy - 19), 38, 38}, 24, c);

        char buf[16];
        std::snprintf(buf, sizeof(buf), "%05.2f%%", s.predictions[d] * 100.0f);
        DrawText(buf, cx + 38, cy - 12, 24, c);
    }
}

static void drawMainPanel(AppState &s, bool classifying) {
    DrawRectangleLinesEx(Rectangle{18, 14, 902, 576}, 2, BLACK);

    drawCanvas(s.canvas);
    drawPredictionList(s);

    const std::string label = "Predicted Number: " +
        (s.predictedDigit >= 0 ? std::to_string(s.predictedDigit) : std::string("#"));
    drawBoldText(label, 626, 317, 24);

    // Small status line under the predicted number
    if (!s.classifyError.empty()) {
        DrawText(s.classifyError.c_str(), 626, 343, 10, RED);
    } else if (classifying) {
        DrawText("Classifying...", 660, 343, 24, DARKGRAY);
    }

    if (button(Rectangle{623, 475, 232, 38}, "Clear Canvas", 24)) {
        clearCanvas(s);
        resetPredictions(s);
    }
    if (button(Rectangle{623, 533, 232, 38}, "Exit", 24)) {
        s.shouldExit = true;
    }

}

// Main Handler
int main() {
    InitWindow(SCREEN_W, SCREEN_H, "Digit Recognizer");
    SetExitKey(KEY_NULL);
    SetTargetFPS(60);

    AppState state;

    std::future<ClassifyResult> pending;   // classify.exe running on a worker thread
    bool classifyQueued = false;           // A stroke ended and the canvas needs (re)classifying

    while (!WindowShouldClose() && !state.shouldExit) {
        updateCanvas(state);

        // Classify when a stroke finishes (mouse released), not on every frame
        if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT) || IsMouseButtonReleased(MOUSE_BUTTON_RIGHT)) {
            classifyQueued = true;
        }

        // Collect a finished result
        if (pending.valid() &&
            pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            ClassifyResult r = pending.get();
            // Ignore a stale result if the canvas was cleared in the meantime
            if (!canvasIsEmpty(state.canvas)) {
                applyResult(state, r);
            }
        }

        // Start a new run once the previous one is done
        if (classifyQueued && !pending.valid()) {
            classifyQueued = false;
            if (canvasIsEmpty(state.canvas)) {
                resetPredictions(state);
            } else if (!exportCanvasPng(state.canvas, CANVAS_PNG)) {
                state.classifyError = std::string("Could not write ") + CANVAS_PNG + " (does the folder exist?)";
            } else {
                pending = std::async(std::launch::async, runClassifier,
                                     std::string(CLASSIFIER_EXE), std::string(CANVAS_PNG), state.weightsPath);
            }
        }

        BeginDrawing();
        ClearBackground(WHITE);
        drawMainPanel(state, pending.valid());
        EndDrawing();
    }

    // Cleanup (a std::future from std::async waits for the worker to finish when it is destroyed)
    CloseWindow();
    return 0;
}