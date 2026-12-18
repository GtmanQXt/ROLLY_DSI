#!/bin/bash
# Link the current DSi objects (build-blocksds) into a qemu-arm Linux binary.
set -e
S=${ROLLY_SIM:?define ROLLY_SIM}
source $S/env.sh
R=/home/user/timgothecreator/regml
CXX=${ARM_NONE_EABI_PATH}arm-none-eabi-g++
CC=${ARM_NONE_EABI_PATH}arm-none-eabi-gcc
FL="-mthumb -mcpu=arm946e-s+nofp -O2 -g"
DEFS="-DREGML_DSI=1 -DREGML_BLOCKSDS=1 -DREGML_GLMODERN=0 -DREGML_WITH_SDL2=0 -DREGML_240P=0 -DREGML_LOW_MEMORY=1 -DREGML_WITH_FFMPEG=0 -DREGML_HAS_BZIP2=0"
cd $S/sim; XDEF="-DSIMGL -DSIMSND -DSIMTOP -DARM9"
$CC $FL -specs=picolibc.specs -c sys.c -o sys.o
$CC $FL -c crt.S -o crt.o
for f in stubs_snd sim_main simtop; do
  $CXX $FL -std=gnu++20 -specs=picolibc.specs -nostdinc++ -I$S/stdcxx-pico/include/c++/15.2.0 -I$S/stdcxx-pico/include/c++/15.2.0/arm-none-eabi \
    -I$R/src -include $R/src/platform/dsi/blocksds_compat.hpp -isystem $R/include -isystem $S/blocksds/libs/libnds/include $DEFS $XDEF -c $f.cpp -o $f.o
done
cd $R
python3 $S/sim/hookgpu.py $S/sim/gpu_hooked.cpp
$CXX -mthumb -mcpu=arm946e-s+nofp -O2 -g -std=gnu++20 -ffunction-sections -fdata-sections -Wno-psabi -specs=$S/blocksds/sys/crts/ds_arm9.specs -nostdinc++ -I$S/stdcxx-pico/include/c++/15.2.0 -I$S/stdcxx-pico/include/c++/15.2.0/arm-none-eabi -Isrc -include src/platform/dsi/blocksds_compat.hpp -isystem include -isystem $S/deps/out/include -isystem $S/blocksds/libs/libnds/include $DEFS -DREGML_DSI_SIMTRACE -iquote src/platform/dsi -c $S/sim/gpu_hooked.cpp -o $S/sim/gpu_trace.o
OBJS=$(ls build-blocksds/libgcc/*.itcm.o build-blocksds/src/platform/dsi/udiv_itcm.o build-blocksds/src/platform/dsi/mul64_itcm.o build-blocksds/src/platform/dsi/dcmp_itcm.o build-blocksds/src/platform/dsi/fast_stack.o build-blocksds/src/platform/dsi/subtext.o build-blocksds/src/*.o build-blocksds/src/platform/sdl/*.o build-blocksds/src/platform/wii/*.o build-blocksds/src/rendersoftware/*.o build-blocksds/src/video/*.o build-blocksds/src/glmodern/*.o build-blocksds/src/audio/sdl/*.o 2>/dev/null)
$CXX -mthumb -mcpu=arm946e-s+nofp -specs=picolibc.specs -nostartfiles -o $S/sim/${1:-sim}.elf $S/sim/crt.o $S/sim/sys.o $S/sim/stubs_snd.o build-blocksds/src/audio/dsi/output.o $S/sim/sim_main.o build-blocksds/src/platform/dsi/memguard.o $S/sim/tdcmp.o $S/ex3/lcmp.o $S/sim/simtop.o $S/sim/gpu_trace.o $S/simgl/videoGL.o $S/simgl/dynamicArray.o $S/sim/nds/dlmalloc.c.o $S/sim/nds/memcpy.s.o $S/sim/nds/memmove.s.o $S/sim/nds/memset.s.o $S/sim/nds/rmemcpy.s.o $OBJS \
  -L$S/stdcxx-pico/lib -L$S/deps/out/lib -Wl,-T,$S/blocksds/sys/crts/ds_arm9.mem -Wl,-T,$S/blocksds/sys/crts/ds_arm9.ld \
  -Wl,--gc-sections -Wl,--no-warn-rwx-segments -Wl,--use-blx -Wl,--defsym=__dtcm_data_size=0x800 -Wl,--defsym=__sync_synchronize=__sync_synchronize_none \
  -Wl,--start-group -lpng -lz -lstdc++ -lc -lm -lgcc -Wl,--end-group -Wl,-Map,$S/sim/${1:-sim}.map
echo linked $S/sim/${1:-sim}.elf
python3 ${ROLLY_SIM:?define ROLLY_SIM}/sim/fixelf.py ${ROLLY_SIM:?define ROLLY_SIM}/sim/${1:-sim}.elf
