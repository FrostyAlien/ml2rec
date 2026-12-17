#include <gtest/gtest.h>

#include <cstdio>
#include <string>

#include "ml2rec/ml2rec.h"
#include "no_alloc.h"

namespace {

TEST(CApi, ReportsThatMemoryHasRunOut) {
  if (!ml2rec::test::allocatorHooksActive()) {
    GTEST_SKIP() << "global operator new hooks are disabled under Linux TSan";
  }
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  const std::string value(1000, 'x');
  int32_t status = ML2REC_OK;
  bool threw = false;
  {
    const ml2rec::test::ScopedNoMemory oom;
    try {
      status = ml2rec_session_set_tag(s, "key", value.c_str());
    } catch (...) {
      threw = true;
    }
  }
  EXPECT_FALSE(threw) << "an exception crossed the C API";
  EXPECT_EQ(status, ML2REC_ERR_INTERNAL);
  EXPECT_EQ(std::string(ml2rec_last_error()).find("session_set_tag: "), 0u) << ml2rec_last_error();
  ml2rec_session_destroy(s);
}

TEST(CApi, AStartNeedsTheConsentTags) {
  const std::string path = ::testing::TempDir() + "ml2rec_consent.vrs";
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  const char* config = "{\"version\": 1, \"streams\": {\"stats\": {}}}";
  ASSERT_EQ(ml2rec_session_configure(s, config), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_ERR_INVALID_ARG);
  EXPECT_NE(std::string(ml2rec_last_error()).find("consent"), std::string::npos);
  ASSERT_EQ(ml2rec_session_set_tag(s, "consent", "yes"), ML2REC_OK);  // not a value it knows
  EXPECT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_ERR_INVALID_ARG);
  ASSERT_EQ(ml2rec_session_set_tag(s, "consent", "obtained"), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_ERR_INVALID_ARG);
  EXPECT_NE(std::string(ml2rec_last_error()).find("protocol_id"), std::string::npos);
  ASSERT_EQ(ml2rec_session_set_tag(s, "protocol_id", "p01"), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);
  std::remove(path.c_str());
}

}  // namespace
