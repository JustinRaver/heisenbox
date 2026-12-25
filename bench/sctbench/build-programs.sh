#!/usr/bin/env bash
# Runs inside the heisenbox-toolchain container: reads the SCTBench source tar on stdin, writes to /out.
# The work directory is fixed so that the paths in the debug information do not vary.
set -euo pipefail
shopt -s extglob

JOBS=${JOBS:-6}
export USER=sctbench
export LC_ALL=C

CC=riscv64-linux-gnu-gcc
CXX=riscv64-linux-gnu-g++
AR=riscv64-linux-gnu-ar
OPT="-g -O1 -fno-omit-frame-pointer"
LINK="$OPT -static -pthread"
# The suite was written for the permissive compilers of its time.
CFLAGS="$LINK -std=gnu11 -fpermissive"

work=/tmp/sct
mkdir -p "$work"
cd "$work"
tar xf -
for p in /recipe/patches/*.patch; do
  case $(basename "$p") in
    radbench-nspr-* | radbench-js-*) ;; # applied to the unpacked tarballs below
    *) patch -s -p1 < "$p" ;;
  esac
done
B=$work/benchmarks

# dest SUITE NAME ARGS: creates the output directory and its args file, prints the directory.
dest() {
  local d=/out/$1/$2
  mkdir -p "$d"
  if [ -n "$3" ]; then printf '%s\n' "$3" > "$d/args"; else : > "$d/args"; fi
  echo "$d"
}

echo "== chess"
cd "$B/chess"
for n in InterlockedWorkStealQueue InterlockedWorkStealQueueWithState StateWorkStealQueue WorkStealQueue; do
  d=$(dest chess $n 3)
  $CXX $LINK -std=c++0x $n.cpp -o "$d/prog"
done

echo "== concurrent-software-benchmarks"
cd "$B/concurrent-software-benchmarks"
for f in *_bad.c *_sat.c; do
  n=${f%.c}
  d=$(dest concurrent-software-benchmarks "$n" "")
  if head -n 1 "$f" | grep -q '^# 1 '; then
    # These files are x86 preprocessor output. Keep only the lines that came from the program
    # itself (the rest become blank, so line numbers stay) and include the riscv64 headers.
    awk '/^# [0-9]+ "/ { split($0, a, "\""); own = a[2] ~ /^(reorder|twostage|wronglock)_bad\.c$/; print ""; next }
         { print own ? $0 : "" }' "$f" > "$f.own" && mv "$f.own" "$f"
    $CC $CFLAGS -include stdio.h -include stdlib.h -include pthread.h -include assert.h "$f" -o "$d/prog"
  else
    $CC $CFLAGS "$f" -o "$d/prog"
  fi
done

echo "== inspect"
d=$(dest inspect_examples ctrace-test 2)
$CC $CFLAGS -include stdlib.h "$B/inspect_examples/ctrace-test.c" -o "$d/prog"
d=$(dest inspect_benchmarks qsort_mt "-n 32 -f 4 -h 3 -v")
$CC $CFLAGS "$B/inspect_benchmarks/qsort_mt.c" -o "$d/prog"

echo "== safestack"
d=$(dest safestack bug1 "")
$CXX $LINK -std=c++0x "$B/safestack/SafeStack.cpp" -o "$d/prog"

echo "== conc-bugs"
cd "$B/conc-bugs/stringbuffer-jdk1.4"
d=$(dest conc-bugs stringbuffer-jdk1.4 "")
$CXX $LINK -std=gnu++98 -fpermissive main.cpp stringbuffer.cpp -o "$d/prog"

cd "$B/conc-bugs/aget-bug2/aget-devel"
d=$(dest conc-bugs aget-bug2 "-l dl.txt http://www.gnu.org/licenses/gpl.txt")
$CC $CFLAGS -Wall main.c Aget.c Misc.c Head.c Signal.c Download.c Ftp.c Resume.c loadrc.c -o "$d/prog"
cp 0 17573 "$d/" # recorded server replies that replace the network

cd "$B/conc-bugs/pbzip2-0.9.4"
make -s -C bzip2-1.0.6 -j "$JOBS" libbz2.a CC=$CC AR=$AR RANLIB=riscv64-linux-gnu-ranlib \
  CFLAGS="$OPT -D_FILE_OFFSET_BITS=64" > /dev/null
d=$(dest conc-bugs pbzip2-0.9.4 "-k -f -p4 -1 -b1 test.tar")
$CXX $LINK -std=gnu++98 -I bzip2-1.0.6 -D_LARGEFILE64_SOURCE -D_FILE_OFFSET_BITS=64 \
  pbzip2-0.9.4/pbzip2.cpp -o "$d/prog" -Lbzip2-1.0.6 -lbz2
cp test.tar "$d/"

echo "== parsec streamcluster"
for v in "" 2 3; do
  threads=5
  [ "$v" = 2 ] && threads=7
  cd "$B/parsec-2.0/pkgs/kernels/streamcluster$v/src"
  d=$(dest parsec-2.0 streamcluster$v "2 5 1 10 10 5 none output.txt $threads")
  flags="$LINK -std=gnu++98 -fpermissive -DENABLE_THREADS -DPARSEC_VERSION=2.0"
  $CXX $flags streamcluster.cpp parsec_barrier.cpp -o "$d/prog"
  # The expected output comes from the same source with all three barrier fixes enabled.
  $CXX $flags -DSCTBENCH_REFERENCE -DFIX_BUG_1= -DFIX_BUG_2= -DFIX_BUG_3= \
    streamcluster.cpp parsec_barrier.cpp -o reference
  timeout 60 qemu-riscv64 ./reference $(cat "$d/args") 2> /dev/null
  cp output.txt "$d/expected.txt"
done

echo "== splash2"
# splash NAME DIR SOURCES...: expands the .H and .C files with the null macros and compiles.
splash() {
  local name=$1 dir=$2 args=$3 m4flags=$4
  cd "$B/splash2/$dir"
  local macros f c=()
  macros=$(realpath --relative-to=. "$B/splash2/null_macros/c.m4.null")
  for f in *.H; do
    [ -e "$f" ] || continue
    m4 -s $m4flags "$macros" "$f" > "${f%.H}.h"
  done
  for f in *.C; do
    m4 -s $m4flags "$macros" "$f" > "${f%.C}.c"
    c+=("${f%.C}.c")
  done
  d=$(dest splash2 "$name" "$args")
  $CC $CFLAGS -w "${c[@]}" -o "$d/prog" -lm
}
splash barnes apps/barnes "" "-Ulen -Uindex"
splash fft kernels/fft "-p2 -m2 -n4 -l4" ""
splash lu kernels/lu/non_contiguous_blocks "-p2 -n2 -b1" ""

echo "== radbench"
R=$B/radbench/Benchmarks

# nspr VERSION SRCDIR: unpacks NSPR into SRCDIR and builds SRCDIR/libnspr4.a with the defines of
# a default (debug, pthreads) configure. NSPR's own configure predates riscv64.
nspr() {
  local version=$1 dir=$2 top
  mkdir -p "$dir/obj"
  if [ "$3" = bug1 ]; then # bug1 has no NSPR tarball: NSPR is part of its Firefox source tree
    mkdir -p "$dir/nspr-$version/mozilla"
    tar xjf "$R/bug1/src/firefox-src-2009-09-09.tar.bz2" -C "$dir/nspr-$version/mozilla" \
      --strip-components=1 firefox-src/nsprpub
  else
    tar xzf "$R/$3/src/nspr-$version.tar.gz" -C "$dir"
  fi
  top=$dir/nspr-$version/mozilla/nsprpub
  patch -s -p1 -d "$dir/nspr-$version" < "/recipe/patches/radbench-nspr-$version-riscv64.patch"
  cp -r "$top/pr/include" "$dir/include"
  cp "$dir/include/md/_linux.cfg" "$dir/include/prcpucfg.h"
  cp "$top"/lib/ds/pl{arena,arenas,hash}.h "$dir/include/"

  NSPR_DEFINES="-UNDEBUG -DDEBUG=1 -DXP_UNIX=1 -D_GNU_SOURCE=1 -DHAVE_FCNTL_FILE_LOCKING=1
    -DLINUX=1 -DHAVE_LCHOWN=1 -DHAVE_STRERROR=1 -D_REENTRANT=1 -DFORCE_PR_LOG -D_PR_PTHREADS
    -UHAVE_CVAR_BUILT_ON_SEM"
  local f
  for f in "$top"/pr/src/io/pr{fdcach,mwait,iometh,ipv6,mapopt,layer,log,mmap,polevt,prf,scanf,stdio}.c \
    "$top"/pr/src/pthreads/pt{io,synch,thread,misc}.c \
    "$top"/pr/src/threads/pr{cmon,rwlock,tpd}.c \
    "$top"/pr/src/md/prosdep.c \
    "$top"/pr/src/md/unix/{linux,unix,unix_errors,uxproces,uxrng,uxshm,uxwrap}.c \
    "$top"/pr/src/linking/prlink.c "$top"/pr/src/malloc/pr{malloc,mem}.c \
    "$top"/pr/src/memory/*.c "$top"/pr/src/misc/!(pripcsem|dtoa).c; do
    $CC $OPT -pthread -w -std=gnu11 -fpermissive $NSPR_DEFINES -D_NSPR_BUILD_ \
      -I"$dir/include" -I"$dir/include/private" -c "$f" -o "$dir/obj/$(basename "$f" .c).o"
  done
  $AR rcsD "$dir/libnspr4.a" "$dir"/obj/*.o
}

# spidermonkey BUG NSPR_VERSION JS_VERSION: builds libnspr4.a and libjs.a, leaves their directory
# in $rad and changes into js/src.
spidermonkey() {
  rad=$work/radbench${1#bug}
  nspr "$2" "$rad" "$1"
  tar xzf "$R/$1/src/js-$3.tar.gz" -C "$rad"
  patch -s -p1 -d "$rad/js" < "/recipe/patches/radbench-js-$3-riscv64.patch"
  cd "$rad/js/src"
  mkdir -p $obj
  # The two code generators run at build time, so they are built here and run under qemu.
  local gen="$CC $OPT -static -std=gnu11 -w -DXP_UNIX -DSVR4 -DSYSV -DHAVE_LOCALTIME_R
    -DJS_THREADSAFE -I$rad/include -I. -I$obj"
  $gen jscpucfg.c -o $obj/jscpucfg
  qemu-riscv64 $obj/jscpucfg > $obj/jsautocfg.h
  $gen jskwgen.c -o $obj/jskwgen
  qemu-riscv64 $obj/jskwgen $obj/jsautokw.h
  make -s -j "$JOBS" -f Makefile.ref $made CC="$CC -static -std=gnu11 -fpermissive -w" AR=$AR \
    RANLIB=true JS_THREADSAFE=1 OPTIMIZER="$OPT" XCFLAGS="-pthread -I$rad/include" \
    $obj/libjs.a > /dev/null
}
obj=Linux_All_DBG.OBJ
# The headers that the generators wrote. make would build and start these programs once more, without qemu.
made="-o $obj/jsautocfg.h -o $obj/jsautokw.h -o $obj/jsautooplen.h"

# bug1: the JavaScript engine of a Firefox 1.9.2 tree. Firefox's configure needs autoconf 2.13, so
# the engine is built with its own Makefile.ref. That file is out of date: it lists a source file
# that no longer exists, misses a newer one (jstask.cpp) and leaves out the values configure would supply.
rad=$work/radbench1
nspr 4.8 "$rad" bug1
tar xjf "$R/bug1/src/firefox-src-2009-09-09.tar.bz2" -C "$rad" --strip-components=2 firefox-src/js/src
cp "$R"/bug1/src/my-mods/{jsgc,jscntxt,jsatom,jsscript}.cpp "$rad/src/" # as scripts/build-ff.sh does
patch -s -p1 -d "$rad/src" < /recipe/patches/radbench-js-firefox-riscv64.patch
cd "$rad/src"
mkdir -p $obj
sed -i -e '/^[[:space:]]*jslong\.cpp/d' -e 's/^\tjsstr\.cpp.*/&\n\tjstask.cpp\t\\/' Makefile.ref
sed -i -e 's/#undef JS_HAVE_STDINT_H/#define JS_HAVE_STDINT_H 1/' \
  -e 's/#undef JS_BYTES_PER_WORD/#define JS_BYTES_PER_WORD 8/' js-config.h.in
JS_DEFINES="-DJS_BITS_PER_WORD_LOG2=6 -DJS_ALIGN_OF_POINTER=8 -DJS_BYTES_PER_DOUBLE=8"
gen="$CXX $OPT -static -w -DXP_UNIX -DSVR4 -DSYSV -DHAVE_LOCALTIME_R -DJS_THREADSAFE
  -DJS_HAVE_STDINT_H $JS_DEFINES -I$rad/include -I. -I$obj"
$gen jscpucfg.cpp -o $obj/jscpucfg
qemu-riscv64 $obj/jscpucfg > $obj/jsautocfg.h
$gen jskwgen.cpp -o $obj/jskwgen
qemu-riscv64 $obj/jskwgen $obj/jsautokw.h
$gen jsoplengen.cpp -o $obj/jsoplengen
qemu-riscv64 $obj/jsoplengen $obj/jsautooplen.h
# Both libraries define freedtoa; the original links them as shared libraries, where that is harmless.
make -s -j "$JOBS" -f Makefile.ref $made CC="$CC -static -w" \
  CXX="$CXX -static -w -fpermissive -pthread -Dfreedtoa=js_freedtoa -DJS_HAVE_STDINT_H $JS_DEFINES -I$rad/include" \
  AR=$AR RANLIB=true JS_THREADSAFE=1 OPTIMIZER="$OPT" $obj/libjs.a > /dev/null
d=$(dest radbench bug1 "")
$CXX $LINK -fpermissive -DXP_UNIX -DJS_THREADSAFE $JS_DEFINES "$R/bug1/src/test-js.cpp" \
  -I. -I$obj -I$rad/include $obj/libjs.a $rad/libnspr4.a -o "$d/prog" -lm

spidermonkey bug2 4.6.7 1.7.0
d=$(dest radbench bug2 "")
$CXX $LINK -fpermissive "$R/bug2/src/test-ctxt.cpp" -I. -I$obj -I$rad/include \
  $obj/libjs.a $rad/libnspr4.a -o "$d/prog" -lm

spidermonkey bug3 4.7.3 1.8.0-rc1
d=$(dest radbench bug3 "")
$CC $CFLAGS -DXP_UNIX -DJS_THREADSAFE -I. -I$obj -I$rad/include "$R/bug3/src/test.c" \
  $obj/libjs.a $rad/libnspr4.a -o "$d/prog" -lm

# nspr_test BUG NSPR_VERSION SOURCE [EXTRA_SOURCE...]: a test program linked against NSPR alone,
# compiled with the defines the benchmark's build-testharness.sh uses.
nspr_test() {
  local bug=$1 version=$2
  shift 2
  local rad=$work/radbench${bug#bug}
  nspr "$version" "$rad" "$bug"
  local top=$rad/nspr-$version/mozilla/nsprpub
  local extra=()
  if grep -q PL_CreateOptState "$R/$bug/src/$1"; then
    extra=("$top"/lib/libc/src/{plgetopt,strlen,strcmp}.c)
  fi
  d=$(dest radbench "$bug" "")
  $CC $CFLAGS $NSPR_DEFINES -fno-inline -I"$rad/include" -I"$rad/include/private" -I"$top/lib/libc/include" \
    "$R/$bug/src/$1" "${extra[@]}" "$rad/libnspr4.a" -o "$d/prog"
}
nspr_test bug4 4.6.4 threads.c
nspr_test bug5 4.8.6 cvar.c
nspr_test bug6 4.8 rwlock-test.c

echo "built $(find /out -name prog | wc -l) programs"
