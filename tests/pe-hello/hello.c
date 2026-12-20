#include <stdio.h>

#if defined(__arm64ec__) || defined(_M_ARM64EC)
#define ARCH "arm64ec"
#elif defined(__aarch64__)
#define ARCH "aarch64"
#elif defined(__x86_64__)
#define ARCH "x86_64"
#elif defined(__i386__)
#define ARCH "i686"
#else
#define ARCH "unknown"
#endif

int main(void)
{
    printf("hello from %s\n", ARCH);
    return 0;
}
