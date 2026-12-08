Compressed copies of the synthetic disc of tests/disc_file.cpp (no game data). To remake them, run disc_file-test,
then in a new folder with $TMPDIR/smt-disc-file-source/disc.bin:

printf 'FILE "disc.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n' > disc.cue
head -c 100000 /dev/zero > extra.bin
head -c 3000 /dev/zero | tr '\0' 'a' > aaa.bin
printf 'patch bytes' > patch.xdelta
printf 'readme\n' > readme.txt
7z a -tzip -mx=9 disc.zip disc.cue disc.bin extra.bin
7z a -t7z -mx=9 disc.7z aaa.bin disc.cue disc.bin
chdman createcd -i disc.cue -o disc.chd
7z a -tzip -mx=0 disc-chd.zip disc.chd
7z a -tzip patch.zip readme.txt patch.xdelta
7z a -t7z patch.7z readme.txt patch.xdelta

7-Zip 25.01 and chdman 0.276 made the current files.
