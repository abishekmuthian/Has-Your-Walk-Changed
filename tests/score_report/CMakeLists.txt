# Step 10 part 3: the scores in a people directory as JSON, for comparison with
# prototype/score_reference.py. Portable; runs on the host and on QNX.
add_executable(score_report score_report.cpp)
target_link_libraries(score_report PRIVATE people)
