# NDK 的库中，调试信息用 zstd 压缩，没有 zstd 的 binutils 不能读取。去掉各段的压缩标记，内容随后由 strip 删除
use strict;
use warnings;

for my $path (@ARGV) {
    open(my $file, '+<:raw', $path) or die "$path: $!";
    read($file, my $head, 64) >= 52 or die "$path: 不完整";
    my $is64 = ord(substr($head, 4, 1)) == 2;
    my ($start, $size, $count) = $is64 ? (unpack('Q<', substr($head, 40, 8)), unpack('v2', substr($head, 58, 4)))
                                       : (unpack('V', substr($head, 32, 4)), unpack('v2', substr($head, 46, 4)));
    for my $i (0 .. $count - 1) {
        my $at = $start + $i * $size + 8;  # sh_flags，标记都在低 32 位
        seek($file, $at, 0);
        read($file, my $flags, 4);
        seek($file, $at, 0);
        print $file pack('V', unpack('V', $flags) & ~0x800);
    }
    close($file) or die "$path: $!";
}
