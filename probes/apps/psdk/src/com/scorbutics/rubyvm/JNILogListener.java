package com.scorbutics.rubyvm;

public interface JNILogListener {
  void onLogMessage(String message, int source, int level, int interpreterId);
}
