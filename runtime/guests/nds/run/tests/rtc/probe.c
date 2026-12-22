#include "../../ndsmain.c"

static const char *setting;

const char *rl_setting_str(const char *name)
{
    (void)name;
    return setting;
}

void rl_nds_set_time(rl_nds *m, const rl_nds_time *t)
{
    (void)m;
    printf("%u-%u-%u %u:%u:%u\n", t->year, t->month, t->day, t->hour, t->minute, t->second);
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    setting = argv[1];
    start_clock(NULL);
    return 0;
}
