// Portable test runner: builds and runs on Linux/macOS/Windows (no Windows API needed).
int runAnalyzerTests();
int runApiTests();
int runAiTests();
int main() {
    const int analyzerFailures = runAnalyzerTests();
    const int apiFailures = runApiTests();
    const int aiFailures = runAiTests();
    return (analyzerFailures + apiFailures + aiFailures) == 0 ? 0 : 1;
}
