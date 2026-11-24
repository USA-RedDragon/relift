__thread int tv = 7;
int g = 3;
void _start(void){ for(;;){ g += tv; } }
