#include "embedded_shaders.h"

#include "embedded_dxbc/adaptive_downsample_blur_ps.inc"
#include "embedded_dxbc/adaptive_downsample_composite_ps_s16.inc"
#include "embedded_dxbc/adaptive_downsample_composite_ps_s2.inc"
#include "embedded_dxbc/adaptive_downsample_composite_ps_s4.inc"
#include "embedded_dxbc/adaptive_downsample_composite_ps_s8.inc"
#include "embedded_dxbc/adaptive_downsample_mip_ps_f0.inc"
#include "embedded_dxbc/adaptive_downsample_mip_ps_f1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d0_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r0_d1_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p0r1_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d0_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r0_d1_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p4r1_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d0_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r0_d1_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_bilinear_ps_p8r1_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d0_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r0_d1_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p0r1_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d0_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r0_d1_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p4r1_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d0_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r0_d1_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_jinc2_ps_p8r1_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p0r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p4r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_nearest_ps_p8r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d0_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r0_d1_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p0r1_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d0_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r0_d1_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p4r1_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d0_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_centroid_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_centroid_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_none_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_none_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_sample_n1_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r0_d1_sample_n1_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d0_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d0_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d0_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d0_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d0_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d0_sample_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d1_centroid_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d1_centroid_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d1_none_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d1_none_n0_b1.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d1_sample_n0_b0.inc"
#include "embedded_dxbc/batch_textured_xbr_ps_p8r1_d1_sample_n0_b1.inc"
#include "embedded_dxbc/batch_untextured_ps_d0_centroid_p0.inc"
#include "embedded_dxbc/batch_untextured_ps_d0_centroid_p1.inc"
#include "embedded_dxbc/batch_untextured_ps_d0_none_p0.inc"
#include "embedded_dxbc/batch_untextured_ps_d0_none_p1.inc"
#include "embedded_dxbc/batch_untextured_ps_d0_sample_p0.inc"
#include "embedded_dxbc/batch_untextured_ps_d0_sample_p1.inc"
#include "embedded_dxbc/batch_untextured_ps_d1_centroid_p0.inc"
#include "embedded_dxbc/batch_untextured_ps_d1_centroid_p1.inc"
#include "embedded_dxbc/batch_untextured_ps_d1_none_p0.inc"
#include "embedded_dxbc/batch_untextured_ps_d1_none_p1.inc"
#include "embedded_dxbc/batch_untextured_ps_d1_sample_p0.inc"
#include "embedded_dxbc/batch_untextured_ps_d1_sample_p1.inc"
#include "embedded_dxbc/batch_vertex_vs_textured.inc"
#include "embedded_dxbc/batch_vertex_vs_untextured.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s10.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s11.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s12.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s13.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s14.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s15.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s16.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s2.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s3.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s4.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s5.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s6.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s7.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s8.inc"
#include "embedded_dxbc/box_sample_downsample_ps_s9.inc"
#include "embedded_dxbc/copy_ps.inc"
#include "embedded_dxbc/display_ps_d0i0c0m01.inc"
#include "embedded_dxbc/display_ps_d0i0c0m02.inc"
#include "embedded_dxbc/display_ps_d0i0c0m04.inc"
#include "embedded_dxbc/display_ps_d0i0c0m08.inc"
#include "embedded_dxbc/display_ps_d0i0c0m16.inc"
#include "embedded_dxbc/display_ps_d0i0c0m32.inc"
#include "embedded_dxbc/display_ps_d0i1c0m01.inc"
#include "embedded_dxbc/display_ps_d0i1c0m02.inc"
#include "embedded_dxbc/display_ps_d0i1c0m04.inc"
#include "embedded_dxbc/display_ps_d0i1c0m08.inc"
#include "embedded_dxbc/display_ps_d0i1c0m16.inc"
#include "embedded_dxbc/display_ps_d0i1c0m32.inc"
#include "embedded_dxbc/display_ps_d0i2c0m01.inc"
#include "embedded_dxbc/display_ps_d0i2c0m02.inc"
#include "embedded_dxbc/display_ps_d0i2c0m04.inc"
#include "embedded_dxbc/display_ps_d0i2c0m08.inc"
#include "embedded_dxbc/display_ps_d0i2c0m16.inc"
#include "embedded_dxbc/display_ps_d0i2c0m32.inc"
#include "embedded_dxbc/display_ps_d1i0c0m01.inc"
#include "embedded_dxbc/display_ps_d1i0c0m02.inc"
#include "embedded_dxbc/display_ps_d1i0c0m04.inc"
#include "embedded_dxbc/display_ps_d1i0c0m08.inc"
#include "embedded_dxbc/display_ps_d1i0c0m16.inc"
#include "embedded_dxbc/display_ps_d1i0c0m32.inc"
#include "embedded_dxbc/display_ps_d1i0c1m01.inc"
#include "embedded_dxbc/display_ps_d1i0c1m02.inc"
#include "embedded_dxbc/display_ps_d1i0c1m04.inc"
#include "embedded_dxbc/display_ps_d1i0c1m08.inc"
#include "embedded_dxbc/display_ps_d1i0c1m16.inc"
#include "embedded_dxbc/display_ps_d1i0c1m32.inc"
#include "embedded_dxbc/display_ps_d1i1c0m01.inc"
#include "embedded_dxbc/display_ps_d1i1c0m02.inc"
#include "embedded_dxbc/display_ps_d1i1c0m04.inc"
#include "embedded_dxbc/display_ps_d1i1c0m08.inc"
#include "embedded_dxbc/display_ps_d1i1c0m16.inc"
#include "embedded_dxbc/display_ps_d1i1c0m32.inc"
#include "embedded_dxbc/display_ps_d1i1c1m01.inc"
#include "embedded_dxbc/display_ps_d1i1c1m02.inc"
#include "embedded_dxbc/display_ps_d1i1c1m04.inc"
#include "embedded_dxbc/display_ps_d1i1c1m08.inc"
#include "embedded_dxbc/display_ps_d1i1c1m16.inc"
#include "embedded_dxbc/display_ps_d1i1c1m32.inc"
#include "embedded_dxbc/display_ps_d1i2c0m01.inc"
#include "embedded_dxbc/display_ps_d1i2c0m02.inc"
#include "embedded_dxbc/display_ps_d1i2c0m04.inc"
#include "embedded_dxbc/display_ps_d1i2c0m08.inc"
#include "embedded_dxbc/display_ps_d1i2c0m16.inc"
#include "embedded_dxbc/display_ps_d1i2c0m32.inc"
#include "embedded_dxbc/display_ps_d1i2c1m01.inc"
#include "embedded_dxbc/display_ps_d1i2c1m02.inc"
#include "embedded_dxbc/display_ps_d1i2c1m04.inc"
#include "embedded_dxbc/display_ps_d1i2c1m08.inc"
#include "embedded_dxbc/display_ps_d1i2c1m16.inc"
#include "embedded_dxbc/display_ps_d1i2c1m32.inc"
#include "embedded_dxbc/fullscreen_quad_vs.inc"
#include "embedded_dxbc/uv_quad_vs.inc"
#include "embedded_dxbc/vram_copy_ps_pgxp0.inc"
#include "embedded_dxbc/vram_copy_ps_pgxp1.inc"
#include "embedded_dxbc/vram_fill_ps_p0w0i0.inc"
#include "embedded_dxbc/vram_fill_ps_p0w0i1.inc"
#include "embedded_dxbc/vram_fill_ps_p0w1i0.inc"
#include "embedded_dxbc/vram_fill_ps_p0w1i1.inc"
#include "embedded_dxbc/vram_fill_ps_p1w0i0.inc"
#include "embedded_dxbc/vram_fill_ps_p1w0i1.inc"
#include "embedded_dxbc/vram_fill_ps_p1w1i0.inc"
#include "embedded_dxbc/vram_fill_ps_p1w1i1.inc"
#include "embedded_dxbc/vram_read_ps_m1.inc"
#include "embedded_dxbc/vram_read_ps_m16.inc"
#include "embedded_dxbc/vram_read_ps_m2.inc"
#include "embedded_dxbc/vram_read_ps_m32.inc"
#include "embedded_dxbc/vram_read_ps_m4.inc"
#include "embedded_dxbc/vram_read_ps_m8.inc"
#include "embedded_dxbc/vram_update_depth_ps_msaa0.inc"
#include "embedded_dxbc/vram_update_depth_ps_msaa1.inc"
#include "embedded_dxbc/vram_write_ps_pgxp0.inc"
#include "embedded_dxbc/vram_write_ps_pgxp1.inc"

#define SHADER(name) { k_##name, sizeof(k_##name) }

const d3d_shader_t g_d3d_screen_vertex_shader    = SHADER(fullscreen_quad_vs);
const d3d_shader_t g_d3d_screen_uv_vertex_shader = SHADER(uv_quad_vs);
const d3d_shader_t g_d3d_batch_vertex_shaders[2] =
{
   SHADER(batch_vertex_vs_untextured), SHADER(batch_vertex_vs_textured)
};

#define UNTEXTURED(where) \
   { \
      { SHADER(batch_untextured_ps_d0_##where##_p0), SHADER(batch_untextured_ps_d1_##where##_p0) }, \
      { SHADER(batch_untextured_ps_d0_##where##_p1), SHADER(batch_untextured_ps_d1_##where##_p1) } \
   }

const d3d_shader_t g_d3d_untextured_shaders[D3D_INTERPOLATE_COUNT][2][2] =
{
   UNTEXTURED(none), UNTEXTURED(centroid), UNTEXTURED(sample)
};

/* alpha: whether the edges are blended or not, for filters that have both. */
#define TEXTURED_AT(name, kind, where, noperspective, alpha) \
   { \
      SHADER(batch_textured_##name##_ps_##kind##_d0_##where##_##noperspective##alpha), \
      SHADER(batch_textured_##name##_ps_##kind##_d1_##where##_##noperspective##alpha) \
   }
#define TEXTURED(name, kind, alpha) \
   { \
      { TEXTURED_AT(name, kind, none,     n0, alpha), TEXTURED_AT(name, kind, none,     n1, alpha) }, \
      { TEXTURED_AT(name, kind, centroid, n0, alpha), TEXTURED_AT(name, kind, centroid, n1, alpha) }, \
      { TEXTURED_AT(name, kind, sample,   n0, alpha), TEXTURED_AT(name, kind, sample,   n1, alpha) } \
   }
/* These have no colours, so how they are interpolated makes no difference. */
#define TEXTURED_RAW(name, kind, alpha) \
   { \
      { TEXTURED_AT(name, kind, none,     n0, alpha), TEXTURED_AT(name, kind, none,     n0, alpha) }, \
      { TEXTURED_AT(name, kind, centroid, n0, alpha), TEXTURED_AT(name, kind, centroid, n0, alpha) }, \
      { TEXTURED_AT(name, kind, sample,   n0, alpha), TEXTURED_AT(name, kind, sample,   n0, alpha) } \
   }
#define TEXTURED_KINDS(name, alpha) \
   { \
      TEXTURED(name, p0r0, alpha), TEXTURED_RAW(name, p0r1, alpha), \
      TEXTURED(name, p4r0, alpha), TEXTURED_RAW(name, p4r1, alpha), \
      TEXTURED(name, p8r0, alpha), TEXTURED_RAW(name, p8r1, alpha) \
   }

const d3d_shader_t
   g_d3d_textured_shaders[D3D_NUM_TEXTURE_FILTERS][D3D_NUM_TEXTURE_KINDS][D3D_INTERPOLATE_COUNT][2][2] =
{
   TEXTURED_KINDS(nearest, _b0),
   TEXTURED_KINDS(bilinear, _b0),
   TEXTURED_KINDS(bilinear, _b1),
   TEXTURED_KINDS(jinc2, _b0),
   TEXTURED_KINDS(jinc2, _b1),
   TEXTURED_KINDS(xbr, _b0),
   TEXTURED_KINDS(xbr, _b1)
};

const d3d_shader_t g_d3d_copy_shader = SHADER(copy_ps);

const d3d_shader_t g_d3d_vram_fill_shaders[2][2][2] =
{
   {
      { SHADER(vram_fill_ps_p0w0i0), SHADER(vram_fill_ps_p0w0i1) },
      { SHADER(vram_fill_ps_p0w1i0), SHADER(vram_fill_ps_p0w1i1) }
   },
   {
      { SHADER(vram_fill_ps_p1w0i0), SHADER(vram_fill_ps_p1w0i1) },
      { SHADER(vram_fill_ps_p1w1i0), SHADER(vram_fill_ps_p1w1i1) }
   }
};
const d3d_shader_t g_d3d_vram_copy_shaders[2]         = { SHADER(vram_copy_ps_pgxp0), SHADER(vram_copy_ps_pgxp1) };
const d3d_shader_t g_d3d_vram_write_shaders[2]        = { SHADER(vram_write_ps_pgxp0), SHADER(vram_write_ps_pgxp1) };
const d3d_shader_t g_d3d_vram_update_depth_shaders[2] =
{
   SHADER(vram_update_depth_ps_msaa0), SHADER(vram_update_depth_ps_msaa1)
};
const d3d_shader_t g_d3d_vram_read_shaders[D3D_NUM_SAMPLE_COUNTS] =
{
   SHADER(vram_read_ps_m1), SHADER(vram_read_ps_m2), SHADER(vram_read_ps_m4), SHADER(vram_read_ps_m8),
   SHADER(vram_read_ps_m16), SHADER(vram_read_ps_m32)
};

#define DISPLAY(depth, interlaced, chroma) \
   { \
      SHADER(display_ps_##depth##interlaced##chroma##m01), SHADER(display_ps_##depth##interlaced##chroma##m02), \
      SHADER(display_ps_##depth##interlaced##chroma##m04), SHADER(display_ps_##depth##interlaced##chroma##m08), \
      SHADER(display_ps_##depth##interlaced##chroma##m16), SHADER(display_ps_##depth##interlaced##chroma##m32) \
   }

const d3d_shader_t g_d3d_display_shaders[3][3][D3D_NUM_SAMPLE_COUNTS] =
{
   { DISPLAY(d0, i0, c0), DISPLAY(d0, i1, c0), DISPLAY(d0, i2, c0) },
   { DISPLAY(d1, i0, c0), DISPLAY(d1, i1, c0), DISPLAY(d1, i2, c0) },
   { DISPLAY(d1, i0, c1), DISPLAY(d1, i1, c1), DISPLAY(d1, i2, c1) }
};

const d3d_shader_t g_d3d_box_downsample_shaders[D3D_NUM_BOX_SCALES] =
{
   SHADER(box_sample_downsample_ps_s2),
   SHADER(box_sample_downsample_ps_s3),
   SHADER(box_sample_downsample_ps_s4),
   SHADER(box_sample_downsample_ps_s5),
   SHADER(box_sample_downsample_ps_s6),
   SHADER(box_sample_downsample_ps_s7),
   SHADER(box_sample_downsample_ps_s8),
   SHADER(box_sample_downsample_ps_s9),
   SHADER(box_sample_downsample_ps_s10),
   SHADER(box_sample_downsample_ps_s11),
   SHADER(box_sample_downsample_ps_s12),
   SHADER(box_sample_downsample_ps_s13),
   SHADER(box_sample_downsample_ps_s14),
   SHADER(box_sample_downsample_ps_s15),
   SHADER(box_sample_downsample_ps_s16)
};

const d3d_shader_t g_d3d_adaptive_mip_shaders[2] =
{
   SHADER(adaptive_downsample_mip_ps_f0), SHADER(adaptive_downsample_mip_ps_f1)
};
const d3d_shader_t g_d3d_adaptive_blur_shader    = SHADER(adaptive_downsample_blur_ps);
const d3d_shader_t g_d3d_adaptive_composite_shaders[D3D_NUM_COMPOSITE_SCALES] =
{
   SHADER(adaptive_downsample_composite_ps_s2), SHADER(adaptive_downsample_composite_ps_s4),
   SHADER(adaptive_downsample_composite_ps_s8), SHADER(adaptive_downsample_composite_ps_s16)
};
