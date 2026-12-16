int mhgu_game_main(int argc, char **argv);

int main(void) {
    char exe[] = "/app0/eboot.bin";
    char *args[] = {exe, 0};
    return mhgu_game_main(1, args);
}
