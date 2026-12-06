using Posix;

int main () {
    var message = "hello from POSIX\n";
    var written = write (STDOUT_FILENO, message, (size_t) message.length);
    return written == message.length ? 0 : 1;
}
