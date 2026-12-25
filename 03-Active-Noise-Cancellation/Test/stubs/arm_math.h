#ifndef ARM_MATH_H
#define ARM_MATH_H
#include <stdint.h>
#include <math.h>
typedef float float32_t;
#ifndef PI
#define PI 3.14159265358979f
#endif
static inline void arm_scale_f32(float32_t*s,float32_t g,float32_t*d,uint32_t n){for(uint32_t i=0;i<n;i++)d[i]=s[i]*g;}
static inline void arm_mean_f32(float32_t*s,uint32_t n,float32_t*r){float32_t a=0;for(uint32_t i=0;i<n;i++)a+=s[i];*r=a/n;}
static inline void arm_offset_f32(float32_t*s,float32_t o,float32_t*d,uint32_t n){for(uint32_t i=0;i<n;i++)d[i]=s[i]+o;}
static inline void arm_abs_f32(float32_t*s,float32_t*d,uint32_t n){for(uint32_t i=0;i<n;i++)d[i]=fabsf(s[i]);}
static inline void arm_max_f32(float32_t*s,uint32_t n,float32_t*m,uint32_t*ix){*m=s[0];*ix=0;for(uint32_t i=1;i<n;i++)if(s[i]>*m){*m=s[i];*ix=i;}}
static inline float32_t arm_sin_f32(float32_t x){return sinf(x);}
#endif
