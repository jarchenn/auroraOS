/* Merge of 1.7 into 0.9's fuzz_build.py: tests/host/test_media_fuzz.c built
 * as a libFuzzer target (-DMEDIA_LIBFUZZER) links without the host test
 * runner (tests/host/harness.c has its own main); these are the runner's
 * counters that the test file's CHECK macros use. */
int t_failures, t_checks;
const char *t_name = "media-fuzz";
