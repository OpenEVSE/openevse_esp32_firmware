#include "web_server.apple_touch_icon_png.h"
#include "web_server.assets_charts_CVaXURj5_js_gz.h"
#include "web_server.assets_charts_CnsZ1jie_css_gz.h"
#include "web_server.assets_en_C53Sl8aZ_js_gz.h"
#include "web_server.assets_es_BGl7jrnF_js_gz.h"
#include "web_server.assets_fr_DGpFM0gA_js_gz.h"
#include "web_server.assets_hu_BibrDjEC_js_gz.h"
#include "web_server.assets_index_BqCseU_F_css_gz.h"
#include "web_server.assets_index_Onh1zDG3_js_gz.h"
#include "web_server.assets_rolldown_runtime_Dl_DZoUm_js_gz.h"
#include "web_server.assets_vendor_C_BHRkve_js_gz.h"
#include "web_server.favicon_ico.h"
#include "web_server.index_html_gz.h"
#include "web_server.manifest_webmanifest.h"
#include "web_server.pwa_192x192_png.h"
#include "web_server.pwa_512x512_png.h"
#include "web_server.pwa_maskable_512x512_png.h"
#include "web_server.sw_js.h"
StaticFile web_server_static_files[] = {
  { "/apple-touch-icon.png", CONTENT_APPLE_TOUCH_ICON_PNG, sizeof(CONTENT_APPLE_TOUCH_ICON_PNG) - 1, _CONTENT_TYPE_PNG, CONTENT_APPLE_TOUCH_ICON_PNG_ETAG, NULL },
  { "/assets/charts-CVaXURj5.js", CONTENT_CHARTS_CVAXURJ5_JS_GZ, sizeof(CONTENT_CHARTS_CVAXURJ5_JS_GZ) - 1, _CONTENT_TYPE_JS, CONTENT_CHARTS_CVAXURJ5_JS_GZ_ETAG, "gzip" },
  { "/assets/charts-CnsZ1jie.css", CONTENT_CHARTS_CNSZ1JIE_CSS_GZ, sizeof(CONTENT_CHARTS_CNSZ1JIE_CSS_GZ) - 1, _CONTENT_TYPE_CSS, CONTENT_CHARTS_CNSZ1JIE_CSS_GZ_ETAG, "gzip" },
  { "/assets/en-C53Sl8aZ.js", CONTENT_EN_C53SL8AZ_JS_GZ, sizeof(CONTENT_EN_C53SL8AZ_JS_GZ) - 1, _CONTENT_TYPE_JS, CONTENT_EN_C53SL8AZ_JS_GZ_ETAG, "gzip" },
  { "/assets/es-BGl7jrnF.js", CONTENT_ES_BGL7JRNF_JS_GZ, sizeof(CONTENT_ES_BGL7JRNF_JS_GZ) - 1, _CONTENT_TYPE_JS, CONTENT_ES_BGL7JRNF_JS_GZ_ETAG, "gzip" },
  { "/assets/fr-DGpFM0gA.js", CONTENT_FR_DGPFM0GA_JS_GZ, sizeof(CONTENT_FR_DGPFM0GA_JS_GZ) - 1, _CONTENT_TYPE_JS, CONTENT_FR_DGPFM0GA_JS_GZ_ETAG, "gzip" },
  { "/assets/hu-BibrDjEC.js", CONTENT_HU_BIBRDJEC_JS_GZ, sizeof(CONTENT_HU_BIBRDJEC_JS_GZ) - 1, _CONTENT_TYPE_JS, CONTENT_HU_BIBRDJEC_JS_GZ_ETAG, "gzip" },
  { "/assets/index-BqCseU_F.css", CONTENT_INDEX_BQCSEU_F_CSS_GZ, sizeof(CONTENT_INDEX_BQCSEU_F_CSS_GZ) - 1, _CONTENT_TYPE_CSS, CONTENT_INDEX_BQCSEU_F_CSS_GZ_ETAG, "gzip" },
  { "/assets/index-Onh1zDG3.js", CONTENT_INDEX_ONH1ZDG3_JS_GZ, sizeof(CONTENT_INDEX_ONH1ZDG3_JS_GZ) - 1, _CONTENT_TYPE_JS, CONTENT_INDEX_ONH1ZDG3_JS_GZ_ETAG, "gzip" },
  { "/assets/rolldown-runtime-Dl_DZoUm.js", CONTENT_ROLLDOWN_RUNTIME_DL_DZOUM_JS_GZ, sizeof(CONTENT_ROLLDOWN_RUNTIME_DL_DZOUM_JS_GZ) - 1, _CONTENT_TYPE_JS, CONTENT_ROLLDOWN_RUNTIME_DL_DZOUM_JS_GZ_ETAG, "gzip" },
  { "/assets/vendor-C_BHRkve.js", CONTENT_VENDOR_C_BHRKVE_JS_GZ, sizeof(CONTENT_VENDOR_C_BHRKVE_JS_GZ) - 1, _CONTENT_TYPE_JS, CONTENT_VENDOR_C_BHRKVE_JS_GZ_ETAG, "gzip" },
  { "/favicon.ico", CONTENT_FAVICON_ICO, sizeof(CONTENT_FAVICON_ICO) - 1, _CONTENT_TYPE_ICO, CONTENT_FAVICON_ICO_ETAG, NULL },
  { "/index.html", CONTENT_INDEX_HTML_GZ, sizeof(CONTENT_INDEX_HTML_GZ) - 1, _CONTENT_TYPE_HTML, CONTENT_INDEX_HTML_GZ_ETAG, "gzip" },
  { "/manifest.webmanifest", CONTENT_MANIFEST_WEBMANIFEST, sizeof(CONTENT_MANIFEST_WEBMANIFEST) - 1, _CONTENT_TYPE_MANIFEST, CONTENT_MANIFEST_WEBMANIFEST_ETAG, NULL },
  { "/pwa-192x192.png", CONTENT_PWA_192X192_PNG, sizeof(CONTENT_PWA_192X192_PNG) - 1, _CONTENT_TYPE_PNG, CONTENT_PWA_192X192_PNG_ETAG, NULL },
  { "/pwa-512x512.png", CONTENT_PWA_512X512_PNG, sizeof(CONTENT_PWA_512X512_PNG) - 1, _CONTENT_TYPE_PNG, CONTENT_PWA_512X512_PNG_ETAG, NULL },
  { "/pwa-maskable-512x512.png", CONTENT_PWA_MASKABLE_512X512_PNG, sizeof(CONTENT_PWA_MASKABLE_512X512_PNG) - 1, _CONTENT_TYPE_PNG, CONTENT_PWA_MASKABLE_512X512_PNG_ETAG, NULL },
  { "/sw.js", CONTENT_SW_JS, sizeof(CONTENT_SW_JS) - 1, _CONTENT_TYPE_JS, CONTENT_SW_JS_ETAG, NULL },
};
