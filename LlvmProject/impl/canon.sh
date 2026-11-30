clang++ -S -emit-llvm -O3 -Xclang -disable-llvm-passes -Xclang -disable-lifetime-markers -fno-discard-value-names maxcut.cpp
llvm-extract -func=_Z12maxcut_bruteSt6vectorIiSaIiEES_ISt4pairIiiESaIS3_EE maxcut.ll -S -o maxcut_extract.ll
opt -passes="always-inline,sroa,mem2reg,loop-simplify,lcssa,indvars,simplifycfg,instcombine,simplifycfg,instcombine" maxcut_extract.ll -S -o maxcut_canon.ll

# opt -load-pass-plugin=/home/ayaan/llvm23/temp/pass/build/libtemp.so -passes="default<O0>" maxcut_extract.ll -S -print-after-all > fix.ll 2>&1


#
# canonicalize within the clang
# 
# -O3 -Xclang -disable-lifetime-markers is needed because the
# llvm.lifetime.start and llvm.lifetime.end are introduced into the IR at O3 at
# the time of IR generation, and not by any pass that is included in O3.
#
# clang -S -emit-llvm -fpass-plugin=/home/ayaan/llvm23/temp/pass/build/libtemp.so -O3 -Xclang -disable-lifetime-markers -fno-discard-value-names maxcut.cpp -o maxcut_auto.ll
# clang -S -emit-llvm -fpass-plugin=/home/ayaan/llvm23/temp/pass/build/libtemp.so -O3 -Xclang -disable-lifetime-markers -fno-discard-value-names maxcut.cpp -o maxcut_auto.ll > maxcut_auto.txt 2>&1
