import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = ROOT / "src/runtime/hle/audio_bridge.c"


class AudioStreamLifecycleTests(unittest.TestCase):
    def test_stream_owner_operations_share_a_lifecycle_mutex(self):
        source = SOURCE.read_text(encoding="utf-8")
        self.assertIn("pthread_mutex_t stream_mutex;", source)
        self.assertIn(
            "static aaudio_result_t open_aaudio_stream(audio_output *out) {\n"
            "    pthread_mutex_lock(&out->stream_mutex);",
            source,
        )
        self.assertIn(
            "aaudio_result_t start_status = out->stream",
            source,
        )
        self.assertIn(
            "static uint32_t start_output(void *key) {\n"
            "    audio_output *out=find_output(key);if(!out)return 0x2a2;\n"
            "    if(out->paced){",
            source,
        )
        self.assertIn(
            "#if defined(__ANDROID__)\n"
            "    pthread_mutex_lock(&out->stream_mutex);\n"
            "    aaudio_result_t start_status = out->stream",
            source,
        )
        self.assertNotIn(
            "pthread_mutex_lock(&out->mutex);\n"
            "        pthread_cond_broadcast(&out->condition);\n"
            "#if defined(__ANDROID__)\n"
            "        pthread_mutex_lock(&out->stream_mutex);",
            source,
        )
        self.assertGreaterEqual(
            source.count("AAudioStream_requestStop(stopping);"), 2)
        self.assertIn(
            "pthread_mutex_lock(&out->stream_mutex);\n"
            "    if(out->stream)AAudioStream_close(out->stream);\n"
            "    out->stream=NULL;\n"
            "    pthread_mutex_unlock(&out->stream_mutex);",
            source,
        )

    def test_close_joins_workers_before_closing_the_stream(self):
        source = SOURCE.read_text(encoding="utf-8")
        begin = source.index("static void close_output(void *key)")
        end = source.index("\n}", begin) + 2
        close = source[begin:end]
        self.assertLess(close.index("pthread_join(out->worker"),
                        close.index("AAudioStream_close(out->stream)"))
        self.assertLess(close.index("pthread_join(out->endpoint_worker"),
                        close.index("AAudioStream_close(out->stream)"))

    def test_paced_stop_does_not_nest_output_and_stream_mutexes(self):
        source = SOURCE.read_text(encoding="utf-8")
        self.assertIn(
            "pthread_mutex_lock(&out->mutex);pthread_cond_broadcast(&out->condition);\n"
            "        pthread_mutex_unlock(&out->mutex);\n"
            "#if defined(__ANDROID__)\n"
            "        pthread_mutex_lock(&out->stream_mutex);",
            source,
        )


if __name__ == "__main__":
    unittest.main()
