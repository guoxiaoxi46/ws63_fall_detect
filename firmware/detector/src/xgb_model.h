#ifndef XGB_MODEL_H
#define XGB_MODEL_H

#ifdef __cplusplus
extern "C" {
#endif

#define XGB_FEATURE_COUNT 36

float xgb_predict_score(const float *features);
void xgb_predict_proba(const float *features, float *prob0, float *prob1);
int xgb_predict_label(const float *features);

#ifdef __cplusplus
}
#endif

#endif
