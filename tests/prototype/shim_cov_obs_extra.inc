/* Extended C99 coverage matrix for obs_redaction.c and obs_redaction_rules.c.
 * Included directly by tests/prototype/shim_sanitizer_harness.c. */

static char* obs_cov_wrap_json(const char* src) {
    size_t n = strlen(src);
    char* out = (char*)malloc(n * 2u + 16u);
    if (!out) return NULL;
    size_t p = 0u;
    memcpy(out, "{\"m\":\"", 6u);
    p = 6u;
    for (size_t i = 0u; i < n; ++i) {
        char c = src[i];
        if (c == '\\' || c == '"') { out[p++] = '\\'; out[p++] = c; }
        else if (c == '\r') { out[p++] = '\\'; out[p++] = 'r'; }
        else if (c == '\n') { out[p++] = '\\'; out[p++] = 'n'; }
        else if (c == '\t') { out[p++] = '\\'; out[p++] = 't'; }
        else { out[p++] = c; }
    }
    memcpy(out + p, "\"}", 2u);
    p += 2u;
    out[p] = '\0';
    return out;
}

static char* obs_cov_wrap_csv(const char* src) {
    size_t n = strlen(src);
    char* out = (char*)malloc(n * 2u + 4u);
    if (!out) return NULL;
    size_t p = 0u;
    out[p++] = '"';
    for (size_t i = 0u; i < n; ++i) {
        if (src[i] == '"') { out[p++] = '"'; out[p++] = '"'; }
        else { out[p++] = src[i]; }
    }
    out[p++] = '"';
    out[p] = '\0';
    return out;
}

static char* obs_cov_wrap_tube(const char* src) {
    size_t n = strlen(src);
    char* out = (char*)malloc(n + 16u);
    if (!out) return NULL;
    memcpy(out, "tube 5\" ", 8u);
    memcpy(out + 8u, src, n + 1u);
    return out;
}

static char* obs_cov_wrap_note(const char* src) {
    size_t n = strlen(src);
    char* out = (char*)malloc(n + 16u);
    if (!out) return NULL;
    memcpy(out, "\"note\n", 6u);
    memcpy(out + 6u, src, n);
    memcpy(out + 6u + n, " ok\"", 5u);
    return out;
}

static char* obs_cov_wrap_pyrepr(const char* src) {
    size_t n = strlen(src);
    char* out = (char*)malloc(n * 2u + 16u);
    if (!out) return NULL;
    size_t p = 0u;
    memcpy(out, "{'m': '", 7u);
    p = 7u;
    for (size_t i = 0u; i < n; ++i) {
        if (src[i] == '\\' || src[i] == '\'') { out[p++] = '\\'; out[p++] = src[i]; }
        else { out[p++] = src[i]; }
    }
    memcpy(out + p, "'}", 2u);
    p += 2u;
    out[p] = '\0';
    return out;
}

static int obs_cov_write_all_wrappers(int32_t lh, const char* core) {
    if (salus_rt_log_write(lh, SALUS_LOG_INFO, "gw", core) != SALUS_OBS_OK) return 1;
    char* w1 = obs_cov_wrap_json(core);
    char* w2 = obs_cov_wrap_csv(core);
    char* w3 = obs_cov_wrap_tube(core);
    char* w4 = obs_cov_wrap_note(core);
    char* w5 = obs_cov_wrap_pyrepr(core);
    char* w6 = w2 ? obs_cov_wrap_json(w2) : NULL;
    char* w7 = w1 ? obs_cov_wrap_csv(w1) : NULL;
    char* w8 = w1 ? obs_cov_wrap_json(w1) : NULL;
    char* w9 = w7 ? obs_cov_wrap_json(w7) : NULL;
    char* w10 = w6 ? obs_cov_wrap_csv(w6) : NULL;
    char* all[10] = {w1, w2, w3, w4, w5, w6, w7, w8, w9, w10};
    int rc = 0;
    for (int i = 0; i < 10; ++i) {
        if (!all[i]) { rc = 1; continue; }
        if (rc == 0 && salus_rt_log_write(lh, SALUS_LOG_INFO, "gw", all[i]) != SALUS_OBS_OK) rc = 1;
        free(all[i]);
    }
    return rc;
}

static int test_obs_redaction_matrix(const char* dir) {
    char log_path[512];
    char audit_path[512];
    snprintf(log_path, sizeof(log_path), "%s/obs_matrix.jsonl", dir);
    snprintf(audit_path, sizeof(audit_path), "%s/obs_matrix_audit.log", dir);

    int32_t lh = salus_rt_log_open(log_path);
    CHECK(lh > 0);

    static const char* const kCores[] = {
        /* Multiword PHI, embedded SSN/RRN/KR-RRN13, apostrophes, UTF-8 2/3/4-byte & punctuation */
        "patient_name=Kim Min Su, mrn=42",
        "PatientName=John Doe id=7",
        "PHI:Alice Mary Doe; ok",
        "PHI: 900101-1234567 Hong Gildong",
        "PHI: 9001011234567 Hong Gildong",
        "patient_name=Kim 123-45-6789 Min Su, mrn=42",
        "PHI:Jane 123-45-6789 PID|1||TEST-ID||Example^Person",
        "PHI:Sean O'Brien, id=9",
        "PHI:Jean D'\xC3\x89on, id=11",
        "PHI:D'\xC3\x81ngelo, id=12",
        "PHI:\xED\x99\x8D'\xEA\xB8\xB8\xEB\x8F\x99, id=12b",
        "PHI:\xF0\x9F\x98\x80'\xF0\x9F\x98\x81, id=12c",
        "PHI:A\xC2\xA0'B\xE2\x80\x80'C\xE3\x80\x80'D\xEF\xBC\x81'E, id=12d",
        "PHI:BadUtf8\xC0\x80\xE0\x80\x80\xED\xA0\x80\xF0\x80\x80\x80\xF5\x80\x80\x80'X, id=12e",
        "patient_name=\"Jane Smith\", mrn=43",
        "PHI:'Alicia Keys', id=10",
        "patient_name= \" Jane Smith\", mrn=44",
        "PHI:'Jean D\\'Arc', id=13",
        "PHI:'D''Arc', id=14",
        "PHI:John \"Jack\" Doe, id=15",
        "PHI:John 'Jack' Doe, id=16",
        "PHI:'''Jane Smith''', id=17",
        "PHI:James' Smith, id=18",
        "patient_name=\\\"Jane Smith\\\", mrn=45",
        "PHI:\"\"Jane Smith\"\", id=1",
        "PHI:''Jane Smith'', id=2",
        "PHI: \"Jane Smith",
        "PHI:John \"Jack Doe",
        "PHI:\"Jane\" Smith, id=1",
        "patient_name=\\\"Smith, Jane\\\", mrn=45",
        "PHI:O'Brien, id=1, note='x'",
        "patient_name=\"Smith \"\"Jack\"\", Jane\", mrn=45",
        "PHI:'Smith ''Jack'', Jane', id=3",
        "patient_name=\"\"\"Jack\"\" Smith, Jane\", mrn=45",
        "msg=\"PHI:\"Smith \"\"Jack\"\", Jane\", id=1\"",
        "\"PHI:\"\"\"\"\"\"Jack\"\"\"\" Smith, Jane\"\", id=1\"",
        "msg=\"Loaded PHI:Smith\" level=\"info\" patient_name=\"Doe, Jane\"",
        "msg='Loaded PHI:Smith 3' patient_name='Doe, Jane'",
        "path=\"C:\\patient_name=Alice\"",
        "auth=\"Bearer tok\" patient_name=\"\"\"Jack\"\" Smith, Jane\", mrn=45",
        "auth=\"Bearer tok\" patient_name=\"Smith (\"\"Jack\"\"), Jane\", mrn=45",
        "auth=\"Basic dXNlcjpwYXNz\" id=\"ssn=123-45-6789\" k=\"rrn=900101-1234567\" patient_name=\"\"\"Jack\"\" Smith, Jane\", mrn=45",
        /* Quoted tokens, spaced SSN, auth schemes, restarts */
        "msg=\"Bearer \"abc123\"\"",
        "msg=\"Bearer abc\"def\" patient_name=\"Doe, Jane\"",
        "auth=\"Bearer  abc123\"",
        "auth=\"Basic  YWRtaW46cGFzcw==\"",
        "ssn= \"123456789\"",
        "rrn= \"900101-1234567\"",
        "rrn:900101-1234567",
        "Bearer tok,patient_name=\"Jane Smith\"",
        "ssn=123456789|patient_name=Kim Min Su",
        "Bearer Basic YWRtaW46cGFzcw==",
        "Bearer\tBasic\tYWRtaW46cGFzcw==",
        "Bearer patient_name=Kim Min Su",
        "Bearer PID|1||TEST-ID||Example^Person",
        "Bearer tok|PID|1||TEST-ID||Example^Person",
        /* HL7 PID| and NK1| boundaries and outer quote closures */
        "msg=\"PID|1||TEST-ID||Example^Person\"",
        "msg='NK1|1|Smith^Jane|SPO' patient_name='Doe, John'",
        "{\"hl7\":\"PID|1||TEST-ID||Example^Person\",\"ok\":true}",
        "{\"hl7\":\"PID|1||TEST-ID||Example^Person\" , \"ok\":true}",
        "{\"hl7\":\"MSH|1\\rPID|1||TEST-ID||Example^Person\",\"ok\":true}",
        "{\"hl7\":\"MSH|1\\u000dPID|1||TEST-ID||Example^Person\"})",
        "msg=\"PID|1||MRN1||DOE^JOHN \"\"JACK\"\" SMITH||19700101|M\" ok=1",
        "msg=\"PID|1||MRN1||SMITH \"JACK\" , JANE||19700101|M\" ok=1",
        "msg=\"PID|1||MRN1||O'BRIEN\" ; ok=1",
        "{\"hl7\":\"NK1|1|A\"} ; id=1",
        /* Spaced SSN and escaped whitespace restarts / KV assignments */
        "ssn=123 45 6789, id=1",
        "ssn=123\t45\t6789, id=1",
        "ssn=123\\t45\\u00096789, id=1",
        "ssn=123\\u002045\\u00206789, id=1",
        "ssn=\"123 45 6789\"",
        "ssn='123 45 6789'",
        "ssn=\"\" 123 45 6789\"\"",
        "ssn=\"\"\t123 45 6789\"\"",
        "ssn=''123456789''",
        "rrn=''900101-1234567''",
        "Bearer ''abc123''",
        "Basic '' YWRtaW46cGFzcw==''",
        "Basic '' dXNlcjpwYWE=.",
        "Basic '' dXNlcjpwYWE=., id=1",
        "Basic \" dXNlcjpwYXNz=\"?",
        "ssn=\"\" ratio=.5",
        "ssn=\"\" ok=1 level=\"info\"",
        "ssn=\"\" k=\"v\"",
        "ssn=\"\" k=\\\"v\\\"",
        "ssn=\"\" bad=::",
        "ssn=\"\" k=\"unterminated",
        "ssn=\"\" k=\\\"unterminated",
        "Bearer tok\\rPID|1||TEST-ID||Example^Person",
        "Bearer tok\\n\\tpatient_name=Kim Min Su",
        "Bearer tok\\u000dPID|1||TEST-ID||Example^Person",
        "Bearer tok\\u000aPID|1||TEST-ID||Example^Person",
        "Bearer tok\\u0009PID|1||TEST-ID||Example^Person",
        "Bearer tok\\u000cPID|1||TEST-ID||Example^Person",
        "Bearer tok\\u0020PID|1||TEST-ID||Example^Person",
        "Bearer\\u0009TOKSECRET99",
        "Basic\\u0020YWRtaW46cGFzcw==",
        "PHI:\\t'Doe, Alice', id=1",
        "patientname=\\t'Doe; Alice' ok=1",
        "patient_name=\\t' Doe | Alice' ok=1",
        "PHI:\\n'Doe, Alice', id=1",
        "PHI:\\n ok=1",
        "ssn=\\n 123456789, id=1",
        "ssn=\\u000c 123456789 ok=1",
        "Bearer \\r TOKSECRET99, id=1",
        "ssn=\\n ok=1",
        "ssn=\\t 123456789",
        "ssn=\\u0009 123456789",
        "PHI:John\\nPID|1||MRN1||DOE^JOHN",
        "PHI:John\\\\nPID|1||MRN1||DOE^JOHN",
        /* Escaped quotes inside quoted tokens & PHI */
        "Bearer \"tok\\\"midsec\\\"end\", id=1",
        "ssn=\"123\\\"456789\" ok=1",
        "rrn=\"900101\\\"1234567\", id=1",
        "Basic \"dXNl\\\"cjpwYXNz\" ok=1",
        "patient_name=\"Doe \\\"Al\\\", Smith\", id=1",
        "1,\"PHI:\"\"Doe \"\"\"\"Al\"\"\"\", Smith\"\"\",7",
        "1,\"patient_name=\"\"Doe \\\"\"Al\\\"\", Smith\"\"\",7",
        "1,\"Bearer \"\"tok\\\"\" end\"\"\",7",
        "1,\"Bearer \"\"tok\"\"\"\"mid\"\"\"\" end\"\"\",7",
        "Bearer \"tok\"\"mid\"\". end\", id=1",
        "patient_name=\"\"Doe \"\"Al\"\", Smith\"\" ok=1",
        "Bearer \"\"tok\"\"midsec\"\"end\"\" ok=1",
        "ssn='123\"\"456789' ok=1",
        "rrn='900101\"\"1234567' ok=1",
        "Bearer 'tok\"\"mid\"\"end' ok=1",
        "patient_name='Doe \"\"Al\"\", Smith' ok=1",
        "Bearer 'tok\\'midsec\\'end', id=1",
        "ssn='123\\'456789' ok=1",
        "patient_name='O\\'Brien, Alice', id=1",
        "patient_name='Kim\\\\', id=1",
        "ssn=\"\"\"BBBB\"\"DDDD\" ok=1",
        "patient_name=\", Alice\"",
        "patient_name=\"\", id=1",
        "ssn=\",123456789\"",
        "ssn=\" ,123456789\", id=1",
        "PHI:\"\" \"\" ok=1",
        "PHI:\"\"123-45-6789\"\", id=1",
        "PHI:\"123-45-6789\", id=1",
        /* Structured JSON sensitive keys: strings, objects, arrays, numbers, unicode escapes, nested */
        "{\"patient_name\":\"Jane Smith\",\"ssn\":\"123456789\"}",
        "{\"patientname\":\"Jane \\\"Jack\\\" Doe\",\"rrn\":\"9001011234567\",\"ok\":1}",
        "{'patient_name': \"O'Brien, Alice\", 'ssn': '123456789'}",
        "{\"patient_name\":{\"first\":\"Jane\",\"last\":\"Smith\"},\"ok\":1}",
        "{\"ssn\":123456789,\"ok\":1}",
        "{\"patient_name\":\"Jane \\\"ok=1\\\" Doe\",\"status\":1}",
        "{\"patient_name\":{\"first\":\"Kim\\\\\",\"last\":\"Smith\"},\"ok\":1}",
        "{\"patient_name\":\"Kim\\\\\",\"ok\":1}",
        "{\"patient\\u005fname\":\"Jane\",\"ok\":1}",
        "{\"patient\\u005Fname\":\"Jane\",\"ok\":1}",
        "{\"\\u0073\\u0073\\u006e\":\"123456789\",\"ok\":1}",
        "{\"phi\":[\"\",\"Jane\"],\"ok\":1}",
        "{\"phi\":[\"]\",\"Jane\"],\"ok\":1}",
        "{\"phi\":{\"a\":\"\",\"b\":\"Jane\"},\"ok\":1}",
        "{\"phi\":[\"A\\\\\",\"]LEAK_ARR\"],\"ok\":1}",
        "{\"phi\":{\"k\\\\\":\"}LEAK_OBJ\"},\"ok\":1}",
        "{\"phi\":}",
        "{\"phi\": \"\" }",
        "{\"phi\": [{\"x\":\"y\"}]}",
        "{\"m\":\"{\\\"phi\\\"\\u0020:\\\"CANARY_U20\\\"}\"}",
        "{\"m\":\"{\\\"phi\\\":\\\"A\\\\\\\",\\\"\\u0070atient_name\\\":\\\"CANARY_U70\\\"}\"}",
        "\"\"\"\"patient_name\"\":\"\"Alice\"\"\"",
        "\"x,\"\"\"patient_name\"\":\"\"Alice\"\"\"",
        "\"\"\"\"\"\"patient_name\"\":\"\"Alice\"\"\"",
        /* Standalone IDs */
        "raw 123-45-6789 and 900101-1234567 and 9001011234567 done",
        /* Tail-close + bounded KV assignment (is_kv_assignment_bounded_at / is_escaped_ws_sensitive_bounded_at) */
        "patient_name=\\\\\\\"\\\", k=v",
        "patient_name=\\\\\\\"\\\", k==v",
        "patient_name=\\\\\\\"\\\", k= v",
        "patient_name=\\\\\\\"\\\", k=,v",
        "patient_name=\\\\\\\"\\\", k=\\nv",
        "patient_name=\\\\\\\"\\\", k=...",
        "patient_name=\\\\\\\"\\\", k=...v",
        "patient_name=\\\\\\\"\\\", k=...\"",
        "patient_name=\\\\\\\"\\\", k=...\\\"",
        "patient_name=\\\\\\\"\\\", k=... ",
        "patient_name=\\\\\\\"\\\", k=...,x",
        "patient_name=\\\\\\\"\\\", k=...\\nx",
        "patient_name=\\\\\\\"\\\", k=...patient_name=1",
        "patient_name=\\\\\\\"\\\", k=\"val\"",
        "patient_name=\\\\\\\"\\\", k='val'",
        "patient_name=\\\\\\\"\\\", k=\"a\\\"b\\\\c\"",
        "patient_name=\\\\\\\"\\\", k=\"unterm",
        "patient_name=\\\\\\\"\\\", k=\"a,b\"",
        "patient_name=\\\\\\\"\\\", k=\"a\\npatient_name=1\"",
        "patient_name=\\\\\\\"\\\", k=\"a\\n  patient_name=1\"",
        "patient_name=\\\\\\\"\\\", k=\"a\\u0020\\tpatient_name=1\"",
        "patient_name=\\\\\\\"\\\", k=\"a patient_name=1\"",
        "patient_name=\\\\\\\"\\\", k=\" \"",
        "patient_name=\\\\\\\"\\\", k=\".a\"",
        "patient_name=\\\\\\\"\\\", k=\\\"val\\\"",
        "patient_name=\\\\\\\"\\\", k=\\\\\\\"val\\\\\\\"",
        "patient_name=\\\\\\\"\\\", k=\\\\'val\\\\'",
        "patient_name=\\\\\\\"\\\", k=\\\"a\\\\\\\\b\\\\\\\"c\\\"",
        "patient_name=\\\\\\\"\\\", k=\\\"a\\\\\"\"",
        "patient_name=\\\\\\\"\\\", k=\\\"a\"\"b\\\"",
        "patient_name=\\\\\\\"\\\", k=\\\"a\\npatient_name=1\\\"",
        "patient_name=\\\\\\\"\\\", k=\\\"a,b\\\"",
        "patient_name=\\\\\\\"\\\", k=\\\"a\\",
        "patient_name=\\\\\\\"\\\" }",
        "patient_name=\\\\\\\"\\\", }",
        "patient_name=\\\\\\\"\\\", ]",
        "patient_name=\\\\\\\"\\\", )",
        "patient_name=\\\\\\\"\\\", patient_name=Kim",
        "patient_name=\\\\\\\"\\\"; k=v",
        "patient_name=\\\\\\\"\\\"| k=v",
        "patient_name=\\\\\\\"\\\", \"k\\u0031\\u0041\\u0061_-\": 1",
        "patient_name=\\\\\\\"\\\", \"k\\u00GG\": 1",
        "patient_name=\\\\\\\"\\\", \"\"key\"\": 1",
        "patient_name=\\\\\\\"\\\", \"key\"\": 1",
        "patient_name=\\\\\\\"\\\", \\\"k\\u0031\\\": 1",
        "patient_name=\\\\\\\"\\\", \\\"k\\u0041\\\"\\\": 1",
        "patient_name=\\\\\\\"\\\"\\n",
        /* skip_esc_quote_nonclose_backslash_run + is_esc_json_close_after + is_esc_container_close_after */
        "{\"phi\":\"a\\\\\\\\\\\"b\"}",
        "{\\\"phi\\\":\\\"a\\\\\\\\\\\"\\\",\\\"next\\\":1}",
        "{\\\"phi\\\":\\\"a\\\\\\\\\\\"}]}\",\\\"next\\\":1",
        "{\\\"phi\\\":\\\"a\\\\\\\\\\\"}]\\\",\\\"next\\\":1}",
        "{\\\"phi\\\":[\\\"a\\\\\\\\\\\",{\\\"k\\\":1}]}",
        "{\\\"phi\\\":[\\\"a\\\\\\\\\\\",[1],-1,5,true,false,null,\\\"x\\\",'y']}",
        "{\\\"phi\\\":[\\\"a\\\\\\\\\\\":1]}",
        "patient_name=\\\"\\\"\\\"a\\\\\\\\\\\"\\\"\\\" ok=1",
        "patient_name=\\\"\\\"\\\"a\\\\\\\\\\\" ok=1",
        "patient_name=\\\\'a\\\\\\\\\\\\\\\\\\\\' ok=1",
        "patient_name=\\\\\\\"\\\"a\\\\\\\\\\\\\\\\\\\\\\\"\\\" ok=1",
        "\"patient_name='a\\\\'\\\"\"",
        "\"patient_name='a\\\\'\\\", ok=1\"",
        "\"patient_name='a\\\\'\\\\\\\"\"",
        "'patient_name=\"a\\\\\"\\''",
        /* Unbalanced / multi-unit / extra-quote edge cases */
        "patient_name=\\\\\\\"\\\"\\\"\"a\\\\\\\"\\\"\\\"\" ok=1",
        "patient_name=\\\\\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"a",
    };

    const size_t n_cores = sizeof(kCores) / sizeof(kCores[0]);
    for (size_t i = 0u; i < n_cores; ++i) {
        CHECK(obs_cov_write_all_wrappers(lh, kCores[i]) == 0);
    }

    /* Multi-level (5-level) JSON nesting + long backslash/quote runs hitting bounded caps & ObsStrBuf growth */
    {
        char* nested = obs_cov_wrap_json("{\"phi\":\"VAL_5LVL\",\"patient_name\":[\"A\",\"B\"]}");
        CHECK(nested != NULL);
        for (int lvl = 0; lvl < 4; ++lvl) {
            char* next = obs_cov_wrap_json(nested);
            free(nested);
            CHECK(next != NULL);
            nested = next;
        }
        CHECK(salus_rt_log_write(lh, SALUS_LOG_WARN, "gw", nested) == SALUS_OBS_OK);

        /* Over-1024 backslash run and >16 quote run hitting skip_until guards */
        char* huge = (char*)malloc(4096u);
        CHECK(huge != NULL);
        memset(huge, '\\', 1050u);
        memcpy(huge + 1050u, "\"phi\":\"SECRET_BS\"", 18u);
        CHECK(salus_rt_log_write(lh, SALUS_LOG_ERROR, "gw", huge) == SALUS_OBS_OK);

        memset(huge, '"', 40u);
        memcpy(huge + 40u, "patient_name\":\"SECRET_Q\"", 25u);
        CHECK(salus_rt_log_write(lh, SALUS_LOG_INFO, "gw", huge) == SALUS_OBS_OK);

        /* 2KB escaped-ws + token payload growing ObsStrBuf multiple times */
        size_t pos = 0u;
        memcpy(huge + pos, "Bearer ", 7u);
        pos += 7u;
        for (int k = 0; k < 200; ++k) {
            memcpy(huge + pos, "\\r\\n", 4u);
            pos += 4u;
        }
        memcpy(huge + pos, "TAIL_SECRET", 12u);
        CHECK(salus_rt_log_write(lh, SALUS_LOG_INFO, "gw", huge) == SALUS_OBS_OK);

        /* Exercise count_sensitive_patterns (out_alloc == NULL) via salus_rt_audit_append */
        int32_t ah = salus_rt_audit_open(audit_path);
        CHECK(ah > 0);
        CHECK(salus_rt_audit_append(ah, "gw", "CHECK", nested, 1000) == SALUS_OBS_ERR_INVALID);
        CHECK(salus_rt_audit_append(ah, "gw", "CHECK", "{\"patient\\u005fname\":\"Jane\"}", 1001) == SALUS_OBS_ERR_INVALID);
        CHECK(salus_rt_audit_append(ah, "gw", "CHECK", "ok-resource", 1002) == SALUS_OBS_OK);
        CHECK(salus_rt_audit_close(ah) == SALUS_OBS_OK);

        free(huge);
        free(nested);
    }

    CHECK(salus_rt_log_redaction_count(lh) > 500);
    CHECK(salus_rt_log_close(lh) == SALUS_OBS_OK);
    return 0;
}
