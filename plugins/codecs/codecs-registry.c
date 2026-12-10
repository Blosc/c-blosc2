/*
  Copyright (c) 2021  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)
*/

#include "blosc2/codecs-registry.h"
#include "ndlz/ndlz.h"
#include "nf12/nf12.h"
#if defined(USING_CMAKE)
  #include "config.h"
#endif
#if defined(HAVE_ZFP)
  #include "zfp/blosc2-zfp.h"
#endif
#include "blosc-private.h"
#include "blosc2.h"

void register_codecs(void) {
  // May add .free func in future

  blosc2_codec nf12 = BLOSC2_CODEC_DEFAULTS;
  nf12.compcode = nf12.complib = BLOSC_CODEC_NF12;
  nf12.version = 1;
  nf12.compname = "nf12";
  nf12.encoder = nf12_encode;
  nf12.decoder = nf12_decode;
  register_codec_private(&nf12);

  blosc2_codec ndlz = BLOSC2_CODEC_DEFAULTS;
  ndlz.compcode = BLOSC_CODEC_NDLZ;
  ndlz.version = 1;
  ndlz.max_expansion = 0;
  ndlz.complib = BLOSC_CODEC_NDLZ;
  ndlz.encoder = &ndlz_compress;
  ndlz.decoder = &ndlz_decompress;
  ndlz.compname = "ndlz";
  // ndlz.free = NULL;
  register_codec_private(&ndlz);

#if defined(HAVE_ZFP)
  blosc2_codec zfp_acc = BLOSC2_CODEC_DEFAULTS;
  zfp_acc.compcode = BLOSC_CODEC_ZFP_FIXED_ACCURACY;
  zfp_acc.version = 1;
  zfp_acc.max_expansion = 0;
  zfp_acc.complib = BLOSC_CODEC_ZFP_FIXED_ACCURACY;
  zfp_acc.encoder = &zfp_acc_compress;
  zfp_acc.decoder = &zfp_acc_decompress;
  // zfp_acc.free = NULL;
  zfp_acc.compname = "zfp_acc";
  register_codec_private(&zfp_acc);

  blosc2_codec zfp_prec = BLOSC2_CODEC_DEFAULTS;
  zfp_prec.compcode = BLOSC_CODEC_ZFP_FIXED_PRECISION;
  zfp_prec.version = 1;
  zfp_prec.max_expansion = 0;
  zfp_prec.complib = BLOSC_CODEC_ZFP_FIXED_PRECISION;
  zfp_prec.encoder = &zfp_prec_compress;
  zfp_prec.decoder = &zfp_prec_decompress;
  // zfp_prec.free = NULL;
  zfp_prec.compname = "zfp_prec";
  register_codec_private(&zfp_prec);

  blosc2_codec zfp_rate = BLOSC2_CODEC_DEFAULTS;
  zfp_rate.compcode = BLOSC_CODEC_ZFP_FIXED_RATE;
  zfp_rate.version = 1;
  zfp_rate.max_expansion = 0;
  zfp_rate.complib = BLOSC_CODEC_ZFP_FIXED_RATE;
  zfp_rate.encoder = &zfp_rate_compress;
  zfp_rate.decoder = &zfp_rate_decompress;
  // zfp_rate.free = NULL;
  zfp_rate.compname = "zfp_rate";
  register_codec_private(&zfp_rate);
#endif

  blosc2_codec openhtj2k = BLOSC2_CODEC_DEFAULTS;
  openhtj2k.compcode = BLOSC_CODEC_OPENHTJ2K;
  openhtj2k.version = 1;
  openhtj2k.max_expansion = 0;
  openhtj2k.complib = BLOSC_CODEC_OPENHTJ2K;
  openhtj2k.encoder = NULL;
  openhtj2k.decoder = NULL;
  // openhtj2k.free = NULL;
  openhtj2k.compname = "openhtj2k";
  register_codec_private(&openhtj2k);

  blosc2_codec grok = BLOSC2_CODEC_DEFAULTS;
  grok.compcode = BLOSC_CODEC_GROK;
  grok.version = 1;
  grok.max_expansion = 0;
  grok.complib = BLOSC_CODEC_GROK;
  grok.encoder = NULL;
  grok.decoder = NULL;
  // grok.free = NULL;
  grok.compname = "grok";
  register_codec_private(&grok);

  blosc2_codec openzl = BLOSC2_CODEC_DEFAULTS;
  openzl.compcode = BLOSC_CODEC_OPENZL;
  openzl.version = 1;
  openzl.max_expansion = 0;
  openzl.complib = BLOSC_CODEC_OPENZL;
  openzl.encoder = NULL;
  openzl.decoder = NULL;
  // openzl.free = NULL;
  openzl.compname = "openzl";
  register_codec_private(&openzl);

  blosc2_codec j2k = BLOSC2_CODEC_DEFAULTS;
  j2k.compcode = BLOSC_CODEC_J2K;
  j2k.version = 1;
  j2k.max_expansion = 0;
  j2k.complib = BLOSC_CODEC_J2K;
  j2k.encoder = NULL;
  j2k.decoder = NULL;
  // j2k.free = NULL;
  j2k.compname = "j2k";
  register_codec_private(&j2k);

  blosc2_codec htj2k = BLOSC2_CODEC_DEFAULTS;
  htj2k.compcode = BLOSC_CODEC_HTJ2K;
  htj2k.version = 1;
  htj2k.max_expansion = 0;
  htj2k.complib = BLOSC_CODEC_HTJ2K;
  htj2k.encoder = NULL;
  htj2k.decoder = NULL;
  // htj2k.free = NULL;
  htj2k.compname = "htj2k";
  register_codec_private(&htj2k);
}
