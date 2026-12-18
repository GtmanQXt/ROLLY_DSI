import os
import sys
S=os.environ['ROLLY_SIM']
ref=open(S+'/gpu_v30_hooks.cpp').read()
a=ref.index('#ifdef REGML_DSI_SIMTRACE\n// Simulator only'); b=ref.index('#endif\n',a)+7; h1=ref[a:b]
a=ref.index('\n#ifdef REGML_DSI_SIMTRACE\ninline void tr_glBegin'); b=ref.index('#endif\n',a)+7; h2=ref[a:b]
s=open('/home/user/timgothecreator/regml/src/platform/dsi/gpu.cpp').read()
s=s.replace('#include <vector>\n','#include <vector>\n'+h1,1)
anchor='constexpr std::size_t kMaxSizeHints = 1024;\n'
assert anchor in s
s=s.replace(anchor,anchor+h2,1)
open(sys.argv[1],'w').write(s)
