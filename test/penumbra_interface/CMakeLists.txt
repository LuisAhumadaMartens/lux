find_package(absl CONFIG REQUIRED)

add_executable(penumbra_interface_test
  rational_test.cc
  media_time_test.cc
  shared_bytes_test.cc
  encryption_info_test.cc
  encoded_sample_test.cc
  drop_attribution_test.cc
  evidence_test.cc
  stream_info_test.cc)
target_link_libraries(penumbra_interface_test PRIVATE
  penumbra::interface
  absl::int128
  absl::str_format
  absl::strings
  GTest::gtest_main)
lux_target_options(penumbra_interface_test)
gtest_discover_tests(penumbra_interface_test
  TEST_PREFIX "penumbra_interface_test.")

add_library(penumbra_fake_port STATIC fake_network.cc fake_port.cc)
add_library(lux_test::fake_port ALIAS penumbra_fake_port)
target_include_directories(penumbra_fake_port PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(penumbra_fake_port PUBLIC
  penumbra::conformance_support penumbra::interface umbra::base_test_support)
lux_target_options(penumbra_fake_port)

add_executable(penumbra_port_test fallback_demuxer_test.cc network_test.cc port_test.cc)
target_link_libraries(penumbra_port_test PRIVATE
  lux_test::fake_port umbra::base_test_support GTest::gtest_main)
lux_target_options(penumbra_port_test)
gtest_discover_tests(penumbra_port_test TEST_PREFIX "penumbra_port_test.")

add_executable(penumbra_fake_port_conformance_test
  fake_harness.cc fake_port_conformance_test.cc
  ../penumbra_conformance/report_test.cc)
target_link_libraries(penumbra_fake_port_conformance_test PRIVATE
  penumbra::conformance_kit penumbra::conformance_main
  lux_test::fake_port penumbra::interface umbra::base_test_support GTest::gtest)
lux_target_options(penumbra_fake_port_conformance_test)
gtest_discover_tests(penumbra_fake_port_conformance_test
  TEST_PREFIX "penumbra_conformance.")
add_test(NAME penumbra_conformance_report
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/test/penumbra_conformance/check_report.py"
    --executable "$<TARGET_FILE:penumbra_fake_port_conformance_test>"
    --output "${CMAKE_CURRENT_BINARY_DIR}/fake_port_conformance_report.json"
    --port fake --port fake_modelled
    --skipped fake:PresentationConformance
    --skipped fake:EvidenceConformance:ThePortIsAttachedFirstWithTheInitialTicket
    --skipped fake:EvidenceConformance:EveryFrameEndsAsPresentedOrDroppedOnceInOrder
    --skipped fake:EvidenceConformance:ASinkTakeAndARefusalLeaveTheirRecords
    --skipped fake:EvidenceConformance:AudioSpansAreContiguousBetweenSilenceAndSkips
    --skipped fake:EvidenceConformance:SilenceIsNotRecordedWhileTheClockIsHeld
    --skipped fake:EvidenceConformance:TheClockRecordFollowsStartRateChangeAndHold
    --skipped fake:EvidenceConformance:EveryStateEventHasARecordWrittenBeforeIt
    --skipped fake:EvidenceConformance:AfterASeekNoControlRecordCarriesTheOldTicket
    --skipped fake:EvidenceConformance:ARecreatedPlayerContinuesTheTicketSequence
    --ran fake:EvidenceConformance:NothingIsRecordedWithoutARecorder
    --ran fake_modelled:PresentationConformance
    --ran fake_modelled:EvidenceConformance)

add_executable(penumbra_broken_port_conformance_test
  fake_harness.cc broken_port_conformance_test.cc)
target_link_libraries(penumbra_broken_port_conformance_test PRIVATE
  penumbra::conformance_kit penumbra::conformance_main
  lux_test::fake_port penumbra::interface umbra::base_test_support GTest::gtest)
lux_target_options(penumbra_broken_port_conformance_test)
set(_broken_port_expectations
  "broken_reentrant_callback|CallbackThreadingConformance|EventsAreDeliveredInsideACallbackScope"
  "broken_ignored_seek_ticket|SeekTicketConformance|SeekRequiresAStrictlyIncreasingTicket"
  "broken_ignored_seek_ticket|SeekTicketConformance|FlushRequiresAStrictlyIncreasingTicket"
  "broken_ignored_seek_ticket|SeekTicketConformance|StaleWriteIsDiscardedWithoutConsumingTheGrant"
  "broken_non_monotonic_audio_position|ClockConformance|MediaTimeNeverDecreasesWhilePlaying"
  "broken_decoder_flush_retains_grant|ComponentConformance|DecoderFlushInvalidatesOutstandingGrant"
  "broken_decoder_audio_timestamps|ComponentConformance|DecoderProducesFixtureAudio"
  "broken_decoder_flush_leaks_output|ComponentConformance|DecoderRestartsFixtureVideoAfterFlush"
  "broken_decoder_flush_leaks_output|ComponentConformance|DecoderRestartsFixtureAudioAfterFlush"
  "broken_transport_callback_after_stop|TransportConformance|StopIsTheCallbackBarrier"
  "broken_transport_arrival_regresses|TransportConformance|ArrivalTimesNeverDecrease"
  "broken_fallback_retains_recipients|FallbackDemuxerConformance|APortWithoutTheSlotAnswersUnimplemented"
  "broken_elementary_samples_before_streams|StreamProviderConformance|ElementaryStreamDeliversFixtureInOrder"
  "broken_elementary_duplicate_error|StreamProviderConformance|ElementaryStreamReportsFixtureErrorOnce"
  "broken_elementary_ignores_pause|StreamProviderConformance|ElementaryStreamPauseAndResumePreserveDelivery"
  "broken_ready_before_preroll|PresentationConformance|ReadyArrivesOnceAfterPrerollAndHoldsTheClock"
  "broken_presenting_without_ready|PresentationConformance|PresentingNeverPrecedesReady"
  "broken_end_before_last_output|PresentationConformance|EndOfStreamFollowsTheLastOutput"
  "broken_truncation_keeps_grant|TruncationConformance|TruncationReplacesATracksMediaFromAnAccessPoint"
  "broken_truncation_reports_state|TruncationConformance|TruncationReportsNoStateAndLeavesTheOtherTrack"
  "broken_truncation_discards_other_track|TruncationConformance|TruncationReportsNoStateAndLeavesTheOtherTrack"
  "broken_half_known_display|OutputConformance|OutputConditionsAreWellFormedAndStartWithoutOverload")
foreach(_expectation IN LISTS _broken_port_expectations)
  string(REPLACE "|" ";" _fields "${_expectation}")
  list(GET _fields 0 _port)
  list(GET _fields 1 _suite)
  list(GET _fields 2 _case)
  set(_name "penumbra_broken_port.${_port}.${_suite}.${_case}")
  add_test(NAME "${_name}"
    COMMAND penumbra_broken_port_conformance_test
      "--gtest_filter=Conformance/${_suite}.${_case}/${_port}")
  set_tests_properties("${_name}" PROPERTIES WILL_FAIL TRUE)
endforeach()

function(lux_check_broken_evidence port test diagnostic)
  add_test(NAME "penumbra_broken_port.${port}.EvidenceConformance.${test}"
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/test/penumbra_conformance/check_failure.py"
      --executable "$<TARGET_FILE:penumbra_broken_port_conformance_test>"
      --case "Conformance/EvidenceConformance.${test}/${port}"
      --diagnostic "${diagnostic}")
endfunction()

lux_check_broken_evidence(broken_evidence_no_attach
  ThePortIsAttachedFirstWithTheInitialTicket "creating the player wrote no record")
lux_check_broken_evidence(broken_evidence_frame_twice
  EveryFrameEndsAsPresentedOrDroppedOnceInOrder "times and must end once")
lux_check_broken_evidence(broken_evidence_take_unrecorded
  ASinkTakeAndARefusalLeaveTheirRecords "has no video_presented record")
lux_check_broken_evidence(broken_evidence_refusal_unpaired
  ASinkTakeAndARefusalLeaveTheirRecords "has no video_dropped record with the reason")
lux_check_broken_evidence(broken_evidence_audio_gap
  AudioSpansAreContiguousBetweenSilenceAndSkips "no silence or skip lies between them")
lux_check_broken_evidence(broken_evidence_silence_while_held
  SilenceIsNotRecordedWhileTheClockIsHeld "audio was recorded while the clock was held")
lux_check_broken_evidence(broken_evidence_clock_unrecorded
  TheClockRecordFollowsStartRateChangeAndHold "starting the clock wrote no clock record")
lux_check_broken_evidence(broken_evidence_state_unrecorded
  EveryStateEventHasARecordWrittenBeforeIt "was delivered with no record before it")
lux_check_broken_evidence(broken_evidence_stale_ticket
  AfterASeekNoControlRecordCarriesTheOldTicket "after the seek is stale")

file(GLOB _internal_headers CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/penumbra/interface/internal_include/penumbra/interface/*.h")
set(_header_sources "")
foreach(_header IN LISTS _internal_headers)
  get_filename_component(_name "${_header}" NAME)
  set(_source "${CMAKE_CURRENT_BINARY_DIR}/headers/${_name}.cc")
  file(GENERATE OUTPUT "${_source}" CONTENT
    "#include \"penumbra/interface/${_name}\"\nstatic_assert(__cplusplus == 202002L);\n")
  list(APPEND _header_sources "${_source}")
endforeach()
add_library(penumbra_port_header_compile OBJECT ${_header_sources})
target_link_libraries(penumbra_port_header_compile PRIVATE penumbra::interface)
lux_target_options(penumbra_port_header_compile)
set_target_properties(penumbra_port_header_compile PROPERTIES
  CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
