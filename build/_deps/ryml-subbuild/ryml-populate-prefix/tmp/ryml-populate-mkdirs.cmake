# Distributed under the OSI-approved BSD 3-Clause License.  See accompanying
# file LICENSE.rst or https://cmake.org/licensing for details.

cmake_minimum_required(VERSION ${CMAKE_VERSION}) # this file comes with cmake

# If CMAKE_DISABLE_SOURCE_CHANGES is set to true and the source directory is an
# existing directory in our source tree, calling file(MAKE_DIRECTORY) on it
# would cause a fatal error, even though it would be a no-op.
if(NOT EXISTS "C:/Users/omrai/OneDrive/Documents/GitHub/Lyrx/build/_deps/ryml-src")
  file(MAKE_DIRECTORY "C:/Users/omrai/OneDrive/Documents/GitHub/Lyrx/build/_deps/ryml-src")
endif()
file(MAKE_DIRECTORY
  "C:/Users/omrai/OneDrive/Documents/GitHub/Lyrx/build/_deps/ryml-build"
  "C:/Users/omrai/OneDrive/Documents/GitHub/Lyrx/build/_deps/ryml-subbuild/ryml-populate-prefix"
  "C:/Users/omrai/OneDrive/Documents/GitHub/Lyrx/build/_deps/ryml-subbuild/ryml-populate-prefix/tmp"
  "C:/Users/omrai/OneDrive/Documents/GitHub/Lyrx/build/_deps/ryml-subbuild/ryml-populate-prefix/src/ryml-populate-stamp"
  "C:/Users/omrai/OneDrive/Documents/GitHub/Lyrx/build/_deps/ryml-subbuild/ryml-populate-prefix/src"
  "C:/Users/omrai/OneDrive/Documents/GitHub/Lyrx/build/_deps/ryml-subbuild/ryml-populate-prefix/src/ryml-populate-stamp"
)

set(configSubDirs Debug)
foreach(subDir IN LISTS configSubDirs)
    file(MAKE_DIRECTORY "C:/Users/omrai/OneDrive/Documents/GitHub/Lyrx/build/_deps/ryml-subbuild/ryml-populate-prefix/src/ryml-populate-stamp/${subDir}")
endforeach()
if(cfgdir)
  file(MAKE_DIRECTORY "C:/Users/omrai/OneDrive/Documents/GitHub/Lyrx/build/_deps/ryml-subbuild/ryml-populate-prefix/src/ryml-populate-stamp${cfgdir}") # cfgdir has leading slash
endif()
