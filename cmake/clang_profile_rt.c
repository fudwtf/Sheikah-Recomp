unsigned long long __security_cookie = 0x2B992DDFA232ull;
void __security_check_cookie(unsigned long long cookie) { (void)cookie; }
__asm__(".globl __chkstk\n__chkstk:\n\tjmp ___chkstk_ms\n");
