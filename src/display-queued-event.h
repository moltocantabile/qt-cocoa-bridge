/* Private queue storage shared by ordinary and prepared event delivery. */
struct queued_event {
    XEvent payload;
    bool has_key;
    uint64_t key_identity;
    char *text;
    size_t text_length;
    struct gv_direct_event key;
    struct queued_event *next;
};
