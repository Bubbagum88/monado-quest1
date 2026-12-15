/* link-time stand-in for bionic libc.so: names only, the device's real libc is used at run time */
void snprintf(){} void vsnprintf(){} void write(){} void access(){} void __system_property_get(){}
void strcmp(){} void strlen(){} void memset(){} void calloc(){} void free(){} void clock_gettime(){}
void getuid(){} void __libc_init(){}
