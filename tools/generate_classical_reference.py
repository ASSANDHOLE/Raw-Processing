import ast,json,hashlib,sys
from pathlib import Path
root=Path(__file__).resolve().parents[1]/'output/reconstruction-references'
sys.path.insert(0,str((root/'python').resolve()))
import numpy as np
from scipy.ndimage import convolve,convolve1d

def masks_CFA_Bayer(shape, pattern):
    cfa=np.array(list(pattern)).reshape(2,2)
    y,x=np.indices(shape)
    return tuple(cfa[y%2,x%2]==c for c in 'RGB')

env=dict(np=np,as_float_array=lambda a:np.asarray(a,dtype=float),ones=np.ones,
         tsplit=lambda a:tuple(a[...,i] for i in range(a.shape[-1])),tstack=lambda a:np.stack(a,axis=-1),
         convolve=convolve,convolve1d=convolve1d,masks_CFA_Bayer=masks_CFA_Bayer)
for filename in ('menon2007.py','malvar2004.py'):
    module=ast.parse((root/filename).read_text())
    functions=[n for n in module.body if isinstance(n,ast.FunctionDef)]
    for fn in functions:
        fn.returns=None
        for arg in fn.args.args:arg.annotation=None
    # Execute only the inspected upstream numerical functions, with supplied compatibility helpers.
    exec(compile(ast.Module(body=functions,type_ignores=[]),filename,'exec'),env)
cases=[]
for pattern in ('RGGB','GRBG','GBRG','BGGR'):
    rng=np.random.default_rng(1729)
    mosaic=rng.uniform(.03,.97,size=(80,96)).astype(np.float32)*np.float32(65535)
    raw=mosaic.astype(float)/65535
    test=dict(cfa=[['RGB'.index(c) for c in pattern[:2]],['RGB'.index(c) for c in pattern[2:]]],mosaic=mosaic.ravel().tolist())
    for name,func in [('ddfapd','demosaicing_CFA_Bayer_Menon2007'),('mhc','demosaicing_CFA_Bayer_Malvar2004')]:
        rgb=env[func](raw,pattern)
        test[name]=[dict(x=x,y=y,rgb=rgb[y,x].tolist()) for y in range(18,62,5) for x in range(18,78,7)]
    cases.append(test)
result=dict(source='Colour Demosaicing v0.2.6; functions unchanged; float64 SciPy reference; deterministic prepared float32 mosaic',
            sha256={name:hashlib.sha256((root/name).read_bytes()).hexdigest() for name in ['menon2007.py','malvar2004.py']},cases=cases)
Path('tests/fixtures/classical-demosaic.json').write_text(json.dumps(result,separators=(',',':'))+'\n')
print('Reference fixture written:',len(cases),'CFA patterns; 81 RGB comparisons per method and pattern')
