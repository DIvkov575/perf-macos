#include <unistd.h>
#include <fcntl.h>
int main(){ int n=open("/dev/null",O_WRONLY); for(int i=0;i<1000000;i++) write(n,"x",1); return 0; }
