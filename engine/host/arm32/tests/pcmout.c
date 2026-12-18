// The host's PCM output for the targeted runtime tests that include runtime.c: a silent sink. Every block is refused, so the
// audio render thread keeps it. tests/audren.c has its own, which checks what the thread queues.
void *dm_pcmout_open(int ch);
void dm_pcmout_close(void *k);
void dm_pcmout_start(void *k);
int dm_pcmout_append(void *k, void *b);
void *dm_pcmout_released(void *k);
void dm_pcmout_wait(void *k, int ms);

static int key;
void *dm_pcmout_open(int ch) { (void)ch; return &key; }
void dm_pcmout_close(void *k) { (void)k; }
void dm_pcmout_start(void *k) { (void)k; }
int dm_pcmout_append(void *k, void *b) { (void)k; (void)b; return 0; }
void *dm_pcmout_released(void *k) { (void)k; return 0; }
void dm_pcmout_wait(void *k, int ms) { (void)k; (void)ms; }
void dm_pcmout_stop(void *k) { (void)k; }
int dm_pcmout_flush(void *k) { (void)k; return 1; }
