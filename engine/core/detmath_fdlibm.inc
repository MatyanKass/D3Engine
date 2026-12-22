// Kinex (D3 Engine) - fdlibm routines for d3::detmath, included by detmath.cpp only.
//
// Taken from the fdlibm copy shipped with SDL 3.2.28 (src/libm, uClibc lineage):
// s_atan.c, e_atan2.c, e_exp.c, e_log.c, e_log10.c, s_scalbn.c, e_pow.c, k_tan.c.
// Changes: one namespace per source file (their constants share names); word
// access through memcpy helpers; the errno wrappers are dropped; expressions
// that only existed to raise overflow/underflow/divide flags (huge*huge,
// tiny*tiny, x/zero) are written as the value they produce; signed negation of
// a low word is done unsigned. The arithmetic is otherwise untouched: only
// + - * / sqrt and bit moves, so the results are the same bits on every IEEE-754
// platform when built without FMA contraction and fast-math.
/*
 * ====================================================
 * Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
 *
 * Developed at SunPro, a Sun Microsystems, Inc. business.
 * Permission to use, copy, modify, and distribute this
 * software is freely granted, provided that this notice
 * is preserved.
 * ====================================================
 */
// clang-format off

// ---- atan (s_atan.c) ----
namespace src0 {
static const double atanhi[] = {
  4.63647609000806093515e-01, /* atan(0.5)hi 0x3FDDAC67, 0x0561BB4F */
  7.85398163397448278999e-01, /* atan(1.0)hi 0x3FE921FB, 0x54442D18 */
  9.82793723247329054082e-01, /* atan(1.5)hi 0x3FEF730B, 0xD281F69B */
  1.57079632679489655800e+00, /* atan(inf)hi 0x3FF921FB, 0x54442D18 */
};

static const double atanlo[] = {
  2.26987774529616870924e-17, /* atan(0.5)lo 0x3C7A2B7F, 0x222F65E2 */
  3.06161699786838301793e-17, /* atan(1.0)lo 0x3C81A626, 0x33145C07 */
  1.39033110312309984516e-17, /* atan(1.5)lo 0x3C700788, 0x7AF0CBBD */
  6.12323399573676603587e-17, /* atan(inf)lo 0x3C91A626, 0x33145C07 */
};

static const double aT[] = {
  3.33333333333329318027e-01, /* 0x3FD55555, 0x5555550D */
 -1.99999999998764832476e-01, /* 0xBFC99999, 0x9998EBC4 */
  1.42857142725034663711e-01, /* 0x3FC24924, 0x920083FF */
 -1.11111104054623557880e-01, /* 0xBFBC71C6, 0xFE231671 */
  9.09088713343650656196e-02, /* 0x3FB745CD, 0xC54C206E */
 -7.69187620504482999495e-02, /* 0xBFB3B0F2, 0xAF749A6D */
  6.66107313738753120669e-02, /* 0x3FB10D66, 0xA0D03D51 */
 -5.83357013379057348645e-02, /* 0xBFADDE2D, 0x52DEFD9A */
  4.97687799461593236017e-02, /* 0x3FA97B4B, 0x24760DEB */
 -3.65315727442169155270e-02, /* 0xBFA2B444, 0x2C6A6C2F */
  1.62858201153657823623e-02, /* 0x3F90AD3A, 0xE322DA11 */
};

static const double
one   = 1.0,
huge   = 1.0e300;

double fd_atan(double x)
{
    double w,s1,s2,z;
    int32_t ix,hx,id;

    GET_HIGH_WORD(hx,x);
    ix = hx&0x7fffffff;
    if(ix>=0x44100000) {    /* if |x| >= 2^66 */
        u_int32_t low;
        GET_LOW_WORD(low,x);
        if(ix>0x7ff00000||
        (ix==0x7ff00000&&(low!=0)))
        return x+x;        /* NaN */
        if(hx>0) return  atanhi[3]+atanlo[3];
        else     return -atanhi[3]-atanlo[3];
    } if (ix < 0x3fdc0000) {    /* |x| < 0.4375 */
        if (ix < 0x3e200000) {    /* |x| < 2^-29 */
        if(huge+x>one) return x;    /* raise inexact */
        }
        id = -1;
    } else {
    x = fabs(x);
    if (ix < 0x3ff30000) {        /* |x| < 1.1875 */
        if (ix < 0x3fe60000) {    /* 7/16 <=|x|<11/16 */
        id = 0; x = (2.0*x-one)/(2.0+x);
        } else {            /* 11/16<=|x|< 19/16 */
        id = 1; x  = (x-one)/(x+one);
        }
    } else {
        if (ix < 0x40038000) {    /* |x| < 2.4375 */
        id = 2; x  = (x-1.5)/(one+1.5*x);
        } else {            /* 2.4375 <= |x| < 2^66 */
        id = 3; x  = -1.0/x;
        }
    }}
    /* end of argument reduction */
    z = x*x;
    w = z*z;
    /* break sum from i=0 to 10 aT[i]z**(i+1) into odd and even poly */
    s1 = z*(aT[0]+w*(aT[2]+w*(aT[4]+w*(aT[6]+w*(aT[8]+w*aT[10])))));
    s2 = w*(aT[1]+w*(aT[3]+w*(aT[5]+w*(aT[7]+w*aT[9]))));
    if (id<0) return x - x*(s1+s2);
    else {
        z = atanhi[id] - ((x*(s1+s2) - atanlo[id]) - x);
        return (hx<0)? -z:z;
    }
}
}  // namespace src0
using src0::fd_atan;

// ---- atan2 (e_atan2.c) ----
namespace src1 {
static const double
tiny  = 1.0e-300,
zero  = 0.0,
pi_o_4  = 7.8539816339744827900E-01, /* 0x3FE921FB, 0x54442D18 */
pi_o_2  = 1.5707963267948965580E+00, /* 0x3FF921FB, 0x54442D18 */
pi      = 3.1415926535897931160E+00, /* 0x400921FB, 0x54442D18 */
pi_lo   = 1.2246467991473531772E-16; /* 0x3CA1A626, 0x33145C07 */

double fd_atan2(double y, double x)
{
    double z;
    int32_t k,m,hx,hy,ix,iy;
    u_int32_t lx,ly;

    EXTRACT_WORDS(hx,lx,x);
    ix = hx&0x7fffffff;
    EXTRACT_WORDS(hy,ly,y);
    iy = hy&0x7fffffff;
    if((((u_int32_t)ix|((lx|(0u-lx))>>31))>0x7ff00000)||
       (((u_int32_t)iy|((ly|(0u-ly))>>31))>0x7ff00000))    /* x or y is NaN */
       return x+y;
    if(((hx-0x3ff00000)|lx)==0) return fd_atan(y);   /* x=1.0 */
    m = ((hy>>31)&1)|((hx>>30)&2);    /* 2*sign(x)+sign(y) */

    /* when y = 0 */
    if((iy|ly)==0) {
        switch(m) {
        case 0:
        case 1: return y;     /* fd_atan(+-0,+anything)=+-0 */
        case 2: return  pi+tiny;/* fd_atan(+0,-anything) = pi */
        case 3: return -pi-tiny;/* fd_atan(-0,-anything) =-pi */
        }
    }
    /* when x = 0 */
    if((ix|lx)==0) return (hy<0)?  -pi_o_2-tiny: pi_o_2+tiny;

    /* when x is INF */
    if(ix==0x7ff00000) {
        if(iy==0x7ff00000) {
        switch(m) {
            case 0: return  pi_o_4+tiny;/* fd_atan(+INF,+INF) */
            case 1: return -pi_o_4-tiny;/* fd_atan(-INF,+INF) */
            case 2: return  3.0*pi_o_4+tiny;/*fd_atan(+INF,-INF)*/
            case 3: return -3.0*pi_o_4-tiny;/*fd_atan(-INF,-INF)*/
        }
        } else {
        switch(m) {
            case 0: return  zero  ;    /* fd_atan(+...,+INF) */
            case 1: return -zero  ;    /* fd_atan(-...,+INF) */
            case 2: return  pi+tiny  ;    /* fd_atan(+...,-INF) */
            case 3: return -pi-tiny  ;    /* fd_atan(-...,-INF) */
        }
        }
    }
    /* when y is INF */
    if(iy==0x7ff00000) return (hy<0)? -pi_o_2-tiny: pi_o_2+tiny;

    /* compute y/x */
    k = (iy-ix)>>20;
    if(k > 60) z=pi_o_2+0.5*pi_lo;     /* |y/x| >  2**60 */
    else if(hx<0&&k<-60) z=0.0;     /* |y|/x < -2**60 */
    else z=fd_atan(fabs(y/x));        /* safe to do y/x */
    switch (m) {
        case 0: return       z  ;    /* fd_atan(+,+) */
        case 1: {
                  u_int32_t zh;
              GET_HIGH_WORD(zh,z);
              SET_HIGH_WORD(z,zh ^ 0x80000000);
            }
            return       z  ;    /* fd_atan(-,+) */
        case 2: return  pi-(z-pi_lo);/* fd_atan(+,-) */
        default: /* case 3 */
                return  (z-pi_lo)-pi;/* fd_atan(-,-) */
    }
}

/*
 * wrapper atan2(y,x)
 */
}  // namespace src1
using src1::fd_atan2;

// ---- exp (e_exp.c) ----
namespace src2 {
static const double
one    = 1.0,
halF[2]    = {0.5,-0.5,},
huge    = 1.0e+300,
twom1000= 9.33263618503218878990e-302,     /* 2**-1000=0x01700000,0*/
o_threshold=  7.09782712893383973096e+02,  /* 0x40862E42, 0xFEFA39EF */
u_threshold= -7.45133219101941108420e+02,  /* 0xc0874910, 0xD52D3051 */
ln2HI[2]   ={ 6.93147180369123816490e-01,  /* 0x3fe62e42, 0xfee00000 */
         -6.93147180369123816490e-01,},/* 0xbfe62e42, 0xfee00000 */
ln2LO[2]   ={ 1.90821492927058770002e-10,  /* 0x3dea39ef, 0x35793c76 */
         -1.90821492927058770002e-10,},/* 0xbdea39ef, 0x35793c76 */
invln2 =  1.44269504088896338700e+00, /* 0x3ff71547, 0x652b82fe */
P1   =  1.66666666666666019037e-01, /* 0x3FC55555, 0x5555553E */
P2   = -2.77777777770155933842e-03, /* 0xBF66C16C, 0x16BEBD93 */
P3   =  6.61375632143793436117e-05, /* 0x3F11566A, 0xAF25DE2C */
P4   = -1.65339022054652515390e-06, /* 0xBEBBBD41, 0xC5D26BF1 */
P5   =  4.13813679705723846039e-08; /* 0x3E663769, 0x72BEA4D0 */


double fd_exp(double x)    /* default IEEE double exp */
{
    double y;
    double hi = 0.0;
    double lo = 0.0;
    double c;
    double t;
    int32_t k=0;
    int32_t xsb;
    u_int32_t hx;

    GET_HIGH_WORD(hx,x);
    xsb = (hx>>31)&1;        /* sign bit of x */
    hx &= 0x7fffffff;        /* high word of |x| */

    /* filter out non-finite argument */
    if(hx >= 0x40862E42) {            /* if |x|>=709.78... */
            if(hx>=0x7ff00000) {
            u_int32_t lx;
        GET_LOW_WORD(lx,x);
        if(((hx&0xfffff)|lx)!=0)
             return x+x;         /* NaN */
        else return (xsb==0)? x:0.0;    /* exp(+-inf)={inf,0} */
        }
                if(x > o_threshold) return fd_inf(); /* overflow */
        
        if(x < u_threshold) return 0.0; /* underflow */
    }

    /* argument reduction */
    if(hx > 0x3fd62e42) {        /* if  |x| > 0.5 ln2 */
        if(hx < 0x3FF0A2B2) {    /* and |x| < 1.5 ln2 */
        hi = x-ln2HI[xsb]; lo=ln2LO[xsb]; k = 1-xsb-xsb;
        } else {
        k  = (int32_t) (invln2*x+halF[xsb]);
        t  = k;
        hi = x - t*ln2HI[0];    /* t*ln2HI is exact here */
        lo = t*ln2LO[0];
        }
        x  = hi - lo;
    }
    else if(hx < 0x3e300000)  {    /* when |x|<2**-28 */
        if(huge+x>one) return one+x;/* trigger inexact */
    }
    else k = 0;

    /* x is now in primary range */
    t  = x*x;
    c  = x - t*(P1+t*(P2+t*(P3+t*(P4+t*P5))));
    if(k==0)     return one-((x*c)/(c-2.0)-x);
    else         y = one-((lo-(x*c)/(2.0-c))-hi);
    if(k >= -1021) {
        u_int32_t hy;
        GET_HIGH_WORD(hy,y);
        SET_HIGH_WORD(y,hy+(k<<20));    /* add k to y's exponent */
        return y;
    } else {
        u_int32_t hy;
        GET_HIGH_WORD(hy,y);
        SET_HIGH_WORD(y,hy+((k+1000)<<20));    /* add k to y's exponent */
        return y*twom1000;
    }
}

/*
 * wrapper exp(x)
 */
}  // namespace src2
using src2::fd_exp;

// ---- log (e_log.c) ----
namespace src3 {
static const double
ln2_hi  =  6.93147180369123816490e-01,    /* 3fe62e42 fee00000 */
ln2_lo  =  1.90821492927058770002e-10,    /* 3dea39ef 35793c76 */
two54   =  1.80143985094819840000e+16,  /* 43500000 00000000 */
Lg1 = 6.666666666666735130e-01,  /* 3FE55555 55555593 */
Lg2 = 3.999999999940941908e-01,  /* 3FD99999 9997FA04 */
Lg3 = 2.857142874366239149e-01,  /* 3FD24924 94229359 */
Lg4 = 2.222219843214978396e-01,  /* 3FCC71C5 1D8E78AF */
Lg5 = 1.818357216161805012e-01,  /* 3FC74664 96CB03DE */
Lg6 = 1.531383769920937332e-01,  /* 3FC39A09 D078C69F */
Lg7 = 1.479819860511658591e-01;  /* 3FC2F112 DF3E5244 */

static const double zero   =  0.0;

double fd_log(double x)
{
    double hfsq,f,s,z,R,w,t1,t2,dk;
    int32_t k,hx,i,j;
    u_int32_t lx;

    EXTRACT_WORDS(hx,lx,x);

    k=0;
    if (hx < 0x00100000) {            /* x < 2**-1022  */
        if (((hx&0x7fffffff)|lx)==0)
        return -fd_inf();        /* log(+-0)=-inf */
        if (hx<0) return fd_nan();    /* log(-#) = NaN */
        k -= 54; x *= two54; /* subnormal number, scale up x */
        GET_HIGH_WORD(hx,x);
    }
    if (hx >= 0x7ff00000) return x+x;
    k += (hx>>20)-1023;
    hx &= 0x000fffff;
    i = (hx+0x95f64)&0x100000;
    SET_HIGH_WORD(x,hx|(i^0x3ff00000));    /* normalize x or x/2 */
    k += (i>>20);
    f = x-1.0;
    if((0x000fffff&(2+hx))<3) {    /* |f| < 2**-20 */
        if(f==zero) {if(k==0) return zero;  else {dk=(double)k;
                 return dk*ln2_hi+dk*ln2_lo;}
        }
        R = f*f*(0.5-0.33333333333333333*f);
        if(k==0) return f-R; else {dk=(double)k;
                 return dk*ln2_hi-((R-dk*ln2_lo)-f);}
    }
     s = f/(2.0+f);
    dk = (double)k;
    z = s*s;
    i = hx-0x6147a;
    w = z*z;
    j = 0x6b851-hx;
    t1= w*(Lg2+w*(Lg4+w*Lg6));
    t2= z*(Lg1+w*(Lg3+w*(Lg5+w*Lg7)));
    i |= j;
    R = t2+t1;
    if(i>0) {
        hfsq=0.5*f*f;
        if(k==0) return f-(hfsq-s*(hfsq+R)); else
             return dk*ln2_hi-((hfsq-(s*(hfsq+R)+dk*ln2_lo))-f);
    } else {
        if(k==0) return f-s*(f-R); else
             return dk*ln2_hi-((s*(f-R)-dk*ln2_lo)-f);
    }
}

/*
 * wrapper log(x)
 */
}  // namespace src3
using src3::fd_log;

// ---- log10 (e_log10.c) ----
namespace src4 {
static const double
two54      =  1.80143985094819840000e+16, /* 0x43500000, 0x00000000 */
ivln10     =  4.34294481903251816668e-01, /* 0x3FDBCB7B, 0x1526E50E */
log10_2hi  =  3.01029995663611771306e-01, /* 0x3FD34413, 0x509F6000 */
log10_2lo  =  3.69423907715893078616e-13; /* 0x3D59FEF3, 0x11F12B36 */

static const double zero = 0.0;

double fd_log10(double x)
{
    double y,z;
    int32_t i,k,hx;
    u_int32_t lx;

    EXTRACT_WORDS(hx,lx,x);

        k=0;
        if (hx < 0x00100000) {                  /* x < 2**-1022  */
            if (((hx&0x7fffffff)|lx)==0)
                return -fd_inf();             /* log(+-0)=-inf */
            if (hx<0) return fd_nan();        /* log(-#) = NaN */
            k -= 54; x *= two54; /* subnormal number, scale up x */
        GET_HIGH_WORD(hx,x);
        }
    if (hx >= 0x7ff00000) return x+x;
    k += (hx>>20)-1023;
    i  = ((u_int32_t)k&0x80000000)>>31;
        hx = (hx&0x000fffff)|((0x3ff-i)<<20);
        y  = (double)(k+i);
    SET_HIGH_WORD(x,hx);
    z  = y*log10_2lo + ivln10*fd_log(x);
    return  z+y*log10_2hi;
}

/*
 * wrapper log10(X)
 */
}  // namespace src4
using src4::fd_log10;

// ---- scalbn (s_scalbn.c) ----
namespace src5 {
static const double
two54  = 1.80143985094819840000e+16, /* 0x43500000, 0x00000000 */
twom54 = 5.55111512312578270212e-17; /* 0x3C900000, 0x00000000 */

double fd_scalbln(double x, long n)
{
    int32_t k, hx;
    u_int32_t lx;

    EXTRACT_WORDS(hx, lx, x);
    k = (hx & 0x7ff00000) >> 20; /* extract exponent */
    if (k == 0) { /* 0 or subnormal x */
        if ((lx | (hx & 0x7fffffff)) == 0)
            return x; /* +-0 */
        x *= two54;
        GET_HIGH_WORD(hx, x);
        k = ((hx & 0x7ff00000) >> 20) - 54;
    }
    if (k == 0x7ff)
        return x + x; /* NaN or Inf */
    k = (int32_t)(k + n);
    if (k > 0x7fe)
        return std::copysign(fd_inf(), x); /* overflow */
    if (n < -50000)
        return std::copysign(0.0, x); /* underflow */
    if (k > 0) { /* normal result */
        SET_HIGH_WORD(x, (hx & 0x800fffff) | (k << 20));
        return x;
    }
    if (k <= -54) {
        if (n > 50000) /* in case integer overflow in n+k */
            return std::copysign(fd_inf(), x); /* overflow */
        return std::copysign(0.0, x); /* underflow */
    }
    k += 54; /* subnormal result */
    SET_HIGH_WORD(x, (hx & 0x800fffff) | (k << 20));
    return x * twom54;
}

double fd_scalbn(double x, int n)
{
    return fd_scalbln(x, n);
}
}  // namespace src5
using src5::fd_scalbln;
using src5::fd_scalbn;

// ---- pow (e_pow.c) ----
namespace src6 {
static const double
bp[] = {1.0, 1.5,},
dp_h[] = { 0.0, 5.84962487220764160156e-01,}, /* 0x3FE2B803, 0x40000000 */
dp_l[] = { 0.0, 1.35003920212974897128e-08,}, /* 0x3E4CFDEB, 0x43CFD006 */
zero    =  0.0,
one    =  1.0,
two    =  2.0,
two53    =  9007199254740992.0,    /* 0x43400000, 0x00000000 */
    /* poly coefs for (3/2)*(log(x)-2s-2/3*s**3 */
L1  =  5.99999999999994648725e-01, /* 0x3FE33333, 0x33333303 */
L2  =  4.28571428578550184252e-01, /* 0x3FDB6DB6, 0xDB6FABFF */
L3  =  3.33333329818377432918e-01, /* 0x3FD55555, 0x518F264D */
L4  =  2.72728123808534006489e-01, /* 0x3FD17460, 0xA91D4101 */
L5  =  2.30660745775561754067e-01, /* 0x3FCD864A, 0x93C9DB65 */
L6  =  2.06975017800338417784e-01, /* 0x3FCA7E28, 0x4A454EEF */
P1   =  1.66666666666666019037e-01, /* 0x3FC55555, 0x5555553E */
P2   = -2.77777777770155933842e-03, /* 0xBF66C16C, 0x16BEBD93 */
P3   =  6.61375632143793436117e-05, /* 0x3F11566A, 0xAF25DE2C */
P4   = -1.65339022054652515390e-06, /* 0xBEBBBD41, 0xC5D26BF1 */
P5   =  4.13813679705723846039e-08, /* 0x3E663769, 0x72BEA4D0 */
lg2  =  6.93147180559945286227e-01, /* 0x3FE62E42, 0xFEFA39EF */
lg2_h  =  6.93147182464599609375e-01, /* 0x3FE62E43, 0x00000000 */
lg2_l  = -1.90465429995776804525e-09, /* 0xBE205C61, 0x0CA86C39 */
ovt =  8.0085662595372944372e-0017, /* -(1024-log2(ovfl+.5ulp)) */
cp    =  9.61796693925975554329e-01, /* 0x3FEEC709, 0xDC3A03FD =2/(3ln2) */
cp_h  =  9.61796700954437255859e-01, /* 0x3FEEC709, 0xE0000000 =(float)cp */
cp_l  = -7.02846165095275826516e-09, /* 0xBE3E2FE0, 0x145B01F5 =tail of cp_h*/
ivln2    =  1.44269504088896338700e+00, /* 0x3FF71547, 0x652B82FE =1/ln2 */
ivln2_h  =  1.44269502162933349609e+00, /* 0x3FF71547, 0x60000000 =24b 1/ln2*/
ivln2_l  =  1.92596299112661746887e-08; /* 0x3E54AE0B, 0xF85DDF44 =1/ln2 tail*/

double fd_pow(double x, double y)
{
    double z,ax,z_h,z_l,p_h,p_l;
    double y1,t1,t2,r,s,t,u,v,w;
    int32_t i,j,k,yisint,n;
    int32_t hx,hy,ix,iy;
    u_int32_t lx,ly;

    EXTRACT_WORDS(hx,lx,x);
    /* x==1: 1**y = 1 (even if y is NaN) */
    if (hx==0x3ff00000 && lx==0) {
        return x;
    }
    ix = hx&0x7fffffff;

    EXTRACT_WORDS(hy,ly,y);
    iy = hy&0x7fffffff;

    /* y==zero: x**0 = 1 */
    if((iy|ly)==0) return one;

    /* +-NaN return x+y */
    if(ix > 0x7ff00000 || ((ix==0x7ff00000)&&(lx!=0)) ||
       iy > 0x7ff00000 || ((iy==0x7ff00000)&&(ly!=0)))
        return x+y;

    /* determine if y is an odd int when x < 0
     * yisint = 0    ... y is not an integer
     * yisint = 1    ... y is an odd int
     * yisint = 2    ... y is an even int
     */
    yisint  = 0;
    if(hx<0) {
        if(iy>=0x43400000) yisint = 2; /* even integer y */
        else if(iy>=0x3ff00000) {
        k = (iy>>20)-0x3ff;       /* exponent */
        if(k>20) {
            j = ly>>(52-k);
            if(((u_int32_t)j<<(52-k))==ly) yisint = 2-(j&1);
        } else if(ly==0) {
            j = iy>>(20-k);
            if((j<<(20-k))==iy) yisint = 2-(j&1);
        }
        }
    }

    /* special value of y */
    if(ly==0) {
        if (iy==0x7ff00000) {       /* y is +-inf */
            if (((ix-0x3ff00000)|lx)==0)
            return one;            /* +-1**+-inf is 1 (yes, weird rule) */
            if (ix >= 0x3ff00000)   /* (|x|>1)**+-inf = inf,0 */
            return (hy>=0) ? y : zero;
            /* (|x|<1)**-,+inf = inf,0 */
        return (hy<0) ? -y : zero;
        }
        if(iy==0x3ff00000) {    /* y is  +-1 */
        if(hy<0) return one/x; else return x;
        }
        if(hy==0x40000000) return x*x; /* y is  2 */
        if(hy==0x3fe00000) {    /* y is  0.5 */
        if(hx>=0)    /* x >= +0 */
            return std::sqrt(x);
        }
    }

    ax   = fabs(x);
    /* special value of x */
    if(lx==0) {
        if(ix==0x7ff00000||ix==0||ix==0x3ff00000){
        z = ax;            /*x is +-0,+-inf,+-1*/
        if(hy<0) z = one/z;    /* z = (1/|x|) */
        if(hx<0) {
            if(((ix-0x3ff00000)|yisint)==0) {
            z = (z-z)/(z-z); /* (-1)**non-int is NaN */
            } else if(yisint==1)
            z = -z;        /* (x<0)**odd = -(|x|**odd) */
        }
        return z;
        }
    }

    /* (x<0)**(non-int) is NaN */
    if(((((u_int32_t)hx>>31)-1)|yisint)==0) return (x-x)/(x-x);

    /* |y| is huge */
    if(iy>0x41e00000) { /* if |y| > 2**31 */
        if(iy>0x43f00000){    /* if |y| > 2**64, must o/uflow */
        if(ix<=0x3fefffff) return (hy<0)? fd_inf():0.0;
        if(ix>=0x3ff00000) return (hy>0)? fd_inf():0.0;
        }
    /* over/underflow if x is not close to one */
        if(ix<0x3fefffff) return (hy<0)? fd_inf():0.0;
        if(ix>0x3ff00000) return (hy>0)? fd_inf():0.0;
    /* now |1-x| is tiny <= 2**-20, suffice to compute
       log(x) by x-x^2/2+x^3/3-x^4/4 */
        t = x-1;        /* t has 20 trailing zeros */
        w = (t*t)*(0.5-t*(0.3333333333333333333333-t*0.25));
        u = ivln2_h*t;    /* ivln2_h has 21 sig. bits */
        v = t*ivln2_l-w*ivln2;
        t1 = u+v;
        SET_LOW_WORD(t1,0);
        t2 = v-(t1-u);
    } else {
        double s2,s_h,s_l,t_h,t_l;
        n = 0;
    /* take care subnormal number */
        if(ix<0x00100000)
        {ax *= two53; n -= 53; GET_HIGH_WORD(ix,ax); }
        n  += ((ix)>>20)-0x3ff;
        j  = ix&0x000fffff;
    /* determine interval */
        ix = j|0x3ff00000;        /* normalize ix */
        if(j<=0x3988E) k=0;        /* |x|<sqrt(3/2) */
        else if(j<0xBB67A) k=1;    /* |x|<sqrt(3)   */
        else {k=0;n+=1;ix -= 0x00100000;}
        SET_HIGH_WORD(ax,ix);

    /* compute s = s_h+s_l = (x-1)/(x+1) or (x-1.5)/(x+1.5) */
        u = ax-bp[k];        /* bp[0]=1.0, bp[1]=1.5 */
        v = one/(ax+bp[k]);
        s = u*v;
        s_h = s;
        SET_LOW_WORD(s_h,0);
    /* t_h=ax+bp[k] High */
        t_h = zero;
        SET_HIGH_WORD(t_h,((ix>>1)|0x20000000)+0x00080000+(k<<18));
        t_l = ax - (t_h-bp[k]);
        s_l = v*((u-s_h*t_h)-s_h*t_l);
    /* compute log(ax) */
        s2 = s*s;
        r = s2*s2*(L1+s2*(L2+s2*(L3+s2*(L4+s2*(L5+s2*L6)))));
        r += s_l*(s_h+s);
        s2  = s_h*s_h;
        t_h = 3.0+s2+r;
        SET_LOW_WORD(t_h,0);
        t_l = r-((t_h-3.0)-s2);
    /* u+v = s*(1+...) */
        u = s_h*t_h;
        v = s_l*t_h+t_l*s;
    /* 2/(3log2)*(s+...) */
        p_h = u+v;
        SET_LOW_WORD(p_h,0);
        p_l = v-(p_h-u);
        z_h = cp_h*p_h;        /* cp_h+cp_l = 2/(3*log2) */
        z_l = cp_l*p_h+p_l*cp+dp_l[k];
    /* log2(ax) = (s+..)*2/(3*log2) = n + dp_h + z_h + z_l */
        t = (double)n;
        t1 = (((z_h+z_l)+dp_h[k])+t);
        SET_LOW_WORD(t1,0);
        t2 = z_l-(((t1-t)-dp_h[k])-z_h);
    }

    s = one; /* s (sign of result -ve**odd) = -1 else = 1 */
    if(((((u_int32_t)hx>>31)-1)|(yisint-1))==0)
        s = -one;/* (-ve)**(odd int) */

    /* split up y into y1+y2 and compute (y1+y2)*(t1+t2) */
    y1  = y;
    SET_LOW_WORD(y1,0);
    p_l = (y-y1)*t1+y*t2;
    p_h = y1*t1;
    z = p_l+p_h;
    EXTRACT_WORDS(j,i,z);
    if (j>=0x40900000) {                /* z >= 1024 */
        if(((j-0x40900000)|i)!=0)            /* if z > 1024 */
        return s*fd_inf();            /* overflow */
        else {
        if(p_l+ovt>z-p_h) return s*fd_inf();    /* overflow */
        }
    } else if((j&0x7fffffff)>=0x4090cc00 ) {    /* z <= -1075 */
        if(((j-0xc090cc00)|i)!=0)         /* z < -1075 */
        return s*0.0;        /* underflow */
        else {
        if(p_l<=z-p_h) return s*0.0;    /* underflow */
        }
    }
    /*
     * compute 2**(p_h+p_l)
     */
    i = j&0x7fffffff;
    k = (i>>20)-0x3ff;
    n = 0;
    if(i>0x3fe00000) {        /* if |z| > 0.5, set n = [z+0.5] */
        n = j+(0x00100000>>(k+1));
        k = ((n&0x7fffffff)>>20)-0x3ff;    /* new k for n */
        t = zero;
        SET_HIGH_WORD(t,n&~(0x000fffff>>k));
        n = ((n&0x000fffff)|0x00100000)>>(20-k);
        if(j<0) n = -n;
        p_h -= t;
    }
    t = p_l+p_h;
    SET_LOW_WORD(t,0);
    u = t*lg2_h;
    v = (p_l-(t-p_h))*lg2+t*lg2_l;
    z = u+v;
    w = v-(z-u);
    t  = z*z;
    t1  = z - t*(P1+t*(P2+t*(P3+t*(P4+t*P5))));
    r  = (z*t1)/(t1-two)-(w+z*w);
    z  = one-(r-z);
    GET_HIGH_WORD(j,z);
    j += (n<<20);
    if((j>>20)<=0) z = fd_scalbn(z,n);    /* subnormal output */
    else SET_HIGH_WORD(z,j);
    return s*z;
}

/*
 * wrapper pow(x,y) return x**y
 */
}  // namespace src6
using src6::fd_pow;

// ---- tan kernel (k_tan.c) ----
namespace src7 {
static const double
one   =  1.00000000000000000000e+00, /* 0x3FF00000, 0x00000000 */
pio4  =  7.85398163397448278999e-01, /* 0x3FE921FB, 0x54442D18 */
pio4lo=  3.06161699786838301793e-17, /* 0x3C81A626, 0x33145C07 */
T[] =  {
  3.33333333333334091986e-01, /* 0x3FD55555, 0x55555563 */
  1.33333333333201242699e-01, /* 0x3FC11111, 0x1110FE7A */
  5.39682539762260521377e-02, /* 0x3FABA1BA, 0x1BB341FE */
  2.18694882948595424599e-02, /* 0x3F9664F4, 0x8406D637 */
  8.86323982359930005737e-03, /* 0x3F8226E3, 0xE96E8493 */
  3.59207910759131235356e-03, /* 0x3F6D6D22, 0xC9560328 */
  1.45620945432529025516e-03, /* 0x3F57DBC8, 0xFEE08315 */
  5.88041240820264096874e-04, /* 0x3F4344D8, 0xF2F26501 */
  2.46463134818469906812e-04, /* 0x3F3026F7, 0x1A8D1068 */
  7.81794442939557092300e-05, /* 0x3F147E88, 0xA03792A6 */
  7.14072491382608190305e-05, /* 0x3F12B80F, 0x32F0A7E9 */
 -1.85586374855275456654e-05, /* 0xBEF375CB, 0xDB605373 */
  2.59073051863633712884e-05, /* 0x3EFB2A70, 0x74BF7AD4 */
};

double fd_kernel_tan(double x, double y, int iy)
{
    double z,r,v,w,s;
    int32_t ix,hx;
    GET_HIGH_WORD(hx,x);
    ix = hx&0x7fffffff;    /* high word of |x| */
    if(ix<0x3e300000)            /* x < 2**-28 */
        {if((int)x==0) {            /* generate inexact */
            u_int32_t low;
        GET_LOW_WORD(low,x);
        if(((ix|low)|(iy+1))==0) return one/fabs(x);
        else return (iy==1)? x: -one/x;
        }
        }
    if(ix>=0x3FE59428) {             /* |x|>=0.6744 */
        if(hx<0) {x = -x; y = -y;}
        z = pio4-x;
        w = pio4lo-y;
        x = z+w; y = 0.0;
    }
    z    =  x*x;
    w     =  z*z;
    /* Break x^5*(T[1]+x^2*T[2]+...) into
     *      x^5(T[1]+x^4*T[3]+...+x^20*T[11]) +
     *      x^5(x^2*(T[2]+x^4*T[4]+...+x^22*[T12]))
     */
    r = T[1]+w*(T[3]+w*(T[5]+w*(T[7]+w*(T[9]+w*T[11]))));
    v = z*(T[2]+w*(T[4]+w*(T[6]+w*(T[8]+w*(T[10]+w*T[12])))));
    s = z*x;
    r = y + z*(s*(r+v)+y);
    r += T[0]*s;
    w = x+r;
    if(ix>=0x3FE59428) {
        v = (double)iy;
        return (double)(1-((hx>>30)&2))*(v-2.0*(x-(w*w/(w+v)-r)));
    }
    if(iy==1) return w;
    else {        /* if allow error up to 2 ulp,
               simply return -1.0/(x+r) here */
     /*  compute -1.0/(x+r) accurately */
        double a,t;
        z  = w;
        SET_LOW_WORD(z,0);
        v  = r-(z - x);     /* z+v = r+x */
        t = a  = -1.0/w;    /* a = -1.0/w */
        SET_LOW_WORD(t,0);
        s  = 1.0+t*z;
        return t+a*(s+t*v);
    }
}
}  // namespace src7
using src7::fd_kernel_tan;
// clang-format on
