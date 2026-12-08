# Runs ignis_run headless on an audio scene, bounces the audio to a WAV and checks it with check_wav.
# Usage: cmake -DRUN=<ignis_run> -DCHECK=<check_wav> -DOUT=<file.wav> -DSCENE=<scene.json> -DFRAMES=<n> -DCHECK_ARGS="--min-seconds 1;..." -P RunAudioDemo.cmake
execute_process(COMMAND ${RUN} --api vulkan --scene ${SCENE} --headless ${OUT}.png --frames ${FRAMES} --audio-out ${OUT} --validation
                RESULT_VARIABLE r OUTPUT_VARIABLE o ERROR_VARIABLE e)
message("${o}${e}")
if(NOT r EQUAL 0)
  message(FATAL_ERROR "ignis_run failed (${r})")
endif()
execute_process(COMMAND ${CHECK} ${OUT} ${CHECK_ARGS} RESULT_VARIABLE r OUTPUT_VARIABLE o ERROR_VARIABLE e)
message("${o}${e}")
if(NOT r EQUAL 0)
  message(FATAL_ERROR "check_wav failed (${r})")
endif()
