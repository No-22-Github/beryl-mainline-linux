static int my_strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
static int my_strcpy(char *dst, const char *src) {
    int n = 0;
    while ((*dst++ = *src++) != 0) n++;
    return n;
}
int property_get(const char *key, char *value, const char *default_value) {
    if (key && my_strcmp(key, "vendor.connsys.driver.ready") == 0)
        return my_strcpy(value, "yes");
    if (key && my_strcmp(key, "persist.vendor.connsys.chipid") == 0)
        return my_strcpy(value, "0x6855");
    if (key && my_strcmp(key, "vendor.service.nvram_init") == 0)
        return my_strcpy(value, "Ready");
    if (default_value)
        return my_strcpy(value, default_value);
    value[0] = '\0';
    return 0;
}
int property_set(const char *key, const char *value) {
    (void)key; (void)value;
    return 0;
}
