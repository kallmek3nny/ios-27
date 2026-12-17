/* Phase 27a provider: original SDK-free arm64e functions and constants.
 * Compiled by Clang with --target=arm64e-apple-macos -fptrauth-calls
 * -fptrauth-returns. No Apple headers or libraries are used. */
int provider_add(int a, int b) { return a + b; }
int provider_mul(int a, int b) { return a * b; }
int provider_sub(int a, int b) { return a - b; }
const int provider_seed = 40;
const int provider_values[4] = { 3, 5, 7, 11 };
