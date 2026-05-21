#include "main_activity.h"
#include "store.h"
#include "xbox_live.h"
#include "cert_manager.h"
#include "package_source.h"
#include "http_stub.h"
#include "crypto.h"
#include "xbox_httpclient.h"

using namespace FakeJni;

BEGIN_NATIVE_DESCRIPTOR(Base64)
{Function<&Base64::decode> {}, "decode"},
{Function<&Base64::encodeToString> {}, "encodeToString"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(KeySpec)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(X509EncodedKeySpec)
{Constructor<X509EncodedKeySpec, std::shared_ptr<FakeJni::JByteArray>> {}},
{Function<&X509EncodedKeySpec::getEncoded> {}, "getEncoded"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(PublicKey)
{Function<&PublicKey::getEncoded> {}, "getEncoded"},
{Function<&PublicKey::getAlgorithm> {}, "getAlgorithm"},
{Function<&PublicKey::getFormat> {}, "getFormat"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(KeyFactory)
{Function<&KeyFactory::getInstance> {}, "getInstance"},
{Function<&KeyFactory::generatePublic> {}, "generatePublic"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(Signature)
{Function<&Signature::getInstance> {}, "getInstance"},
{Function<&Signature::initVerify> {}, "initVerify"},
{Function<&Signature::update> {}, "update"},
{Function<&Signature::verify> {}, "verify"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(Arrays)
{Function<&Arrays::copyOfRange> {}, "copyOfRange"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(HttpClientRequest)
{Constructor<HttpClientRequest, std::shared_ptr<Context>> {}},
{Function<&HttpClientRequest::setHttpUrl> {}, "setHttpUrl"},
{Function<&HttpClientRequest::setHttpHeader> {}, "setHttpHeader"},
{Function<&HttpClientRequest::setHttpMethodAndBody> {}, "setHttpMethodAndBody"},
{Function<&HttpClientRequest::doRequest> {}, "doRequest"},
{Function<&HttpClientRequest::doRequestAsync> {}, "doRequestAsync"},
{Function<&HttpClientRequest::cancel> {}, "cancel"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(HttpClientResponse)
{Function<&HttpClientResponse::getResponseCode> {}, "getResponseCode"},
{Function<&HttpClientResponse::getNumHeaders> {}, "getNumHeaders"},
{Function<&HttpClientResponse::getHeaderNameAtIndex> {}, "getHeaderNameAtIndex"},
{Function<&HttpClientResponse::getHeaderValueAtIndex> {}, "getHeaderValueAtIndex"},
{Function<&HttpClientResponse::getResponseBodyBytes> {}, "getResponseBodyBytes"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(NetworkObserver)
{Function<&NetworkObserver::Initialize> {}, "Initialize"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(HttpClientWebSocket)
{Constructor<HttpClientWebSocket> {}},
{Function<&HttpClientWebSocket::setHttpHeader> {}, "setHttpHeader"},
{Function<&HttpClientWebSocket::connect> {}, "connect"},
{Function<&HttpClientWebSocket::send> {}, "send"},
{Function<&HttpClientWebSocket::sendBinary> {}, "sendBinary"},
{Function<&HttpClientWebSocket::setPingInterval> {}, "setPingInterval"},
{Function<&HttpClientWebSocket::disconnect> {}, "disconnect"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(BuildVersion)
{Field<&BuildVersion::SDK_INT> {}, "SDK_INT"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(File)
{Function<&File::getPath> {}, "getPath"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(ClassLoader)
{Function<&ClassLoader::loadClass> {}, "loadClass"},
{Function<&ClassLoader::findClass> {}, "findClass"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(Context)
{Function<&Context::getFilesDir> {}, "getFilesDir"},
{Function<&Context::getCacheDir> {}, "getCacheDir"},
{Function<&Context::getClassLoader> {}, "getClassLoader"},
{Function<&Context::getApplicationContext> {}, "getApplicationContext"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(ContextWrapper)
{Function<&ContextWrapper::getFilesDir> {}, "getFilesDir"},
{Function<&ContextWrapper::getCacheDir> {}, "getCacheDir"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(HardwareInfo)
{Function<&HardwareInfo::getAndroidVersion> {}, "getAndroidVersion"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(IBinder)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(View)
{Function<&View::getWindowToken> {}, "getWindowToken"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(Window)
{Function<&Window::getDecorView> {}, "getDecorView"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(Display)
{Function<&Display::getRefreshRate> {}, "getRefreshRate"},
{Function<&Display::getAppVsyncOffsetNanos> {}, "getAppVsyncOffsetNanos"},
{Function<&Display::getPresentationDeadlineNanos> {}, "getPresentationDeadlineNanos"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(WindowManager)
{Function<&WindowManager::getDefaultDisplay> {}, "getDefaultDisplay"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(InputMethodManager)
{Function<&InputMethodManager::showSoftInput> {}, "showSoftInput"},
{Function<&InputMethodManager::hideSoftInputFromWindow> {}, "hideSoftInputFromWindow"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(Activity)
{Function<&Activity::getWindowManager> {}, "getWindowManager"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(NativeActivity)
{Function<&NativeActivity::getWindowManager> {}, "getWindowManager"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(MainActivity)
{Constructor<MainActivity> {}},
{Function<&MainActivity::getAndroidVersion> {}, "getAndroidVersion"},
{Function<&MainActivity::isNetworkEnabled> {}, "isNetworkEnabled"},
{Function<&MainActivity::getLocale> {}, "getLocale"},
{Function<&MainActivity::getDeviceModel> {}, "getDeviceModel"},
{Function<&MainActivity::getExternalStoragePath> {}, "getExternalStoragePath"},
{Function<&MainActivity::getInternalStoragePath> {}, "getInternalStoragePath"},
{Function<&MainActivity::getLegacyDeviceID> {}, "getLegacyDeviceID"},
{Function<&MainActivity::setCachedDeviceId> {}, "setCachedDeviceId"},
{Function<&MainActivity::hasWriteExternalStoragePermission> {}, "hasWriteExternalStoragePermission"},
{Function<&MainActivity::getHardwareInfo> {}, "getHardwareInfo"},
{Function<&MainActivity::createUUID> {}, "createUUID"},
{Function<&MainActivity::getFileDataBytes> {}, "getFileDataBytes"},
{Function<&MainActivity::getIPAddresses> {}, "getIPAddresses"},
{Function<&MainActivity::getBroadcastAddresses> {}, "getBroadcastAddresses"},
{Function<&MainActivity::showKeyboard> {}, "showKeyboard"},
{Function<&MainActivity::hideKeyboard> {}, "hideKeyboard"},
{Function<&MainActivity::updateTextboxText> {}, "updateTextboxText"},
{Function<&MainActivity::getCursorPosition> {}, "getCursorPosition"},
{Function<&MainActivity::getUsedMemory> {}, "getUsedMemory"},
{Function<&MainActivity::getFreeMemory> {}, "getFreeMemory"},
{Function<&MainActivity::getTotalMemory> {}, "getTotalMemory"},
{Function<&MainActivity::getMemoryLimit> {}, "getMemoryLimit"},
{Function<&MainActivity::getAvailableMemory> {}, "getAvailableMemory"},
{Function<&MainActivity::pickImage> {}, "pickImage"},
{Function<&MainActivity::getDisplayWidth> {}, "getDisplayWidth"},
{Function<&MainActivity::getDisplayHeight> {}, "getDisplayHeight"},
{Function<&MainActivity::getScreenWidth> {}, "getScreenWidth"},
{Function<&MainActivity::getScreenHeight> {}, "getScreenHeight"},
{Function<&MainActivity::getPlatformDpi> {}, "getPlatformDpi"},
{Function<&MainActivity::isTablet> {}, "isTablet"},
{Function<&MainActivity::runNativeCallbackOnUiThread> {}, "runNativeCallbackOnUiThread"},
{Function<&MainActivity::isChromebook> {}, "isChromebook"},
{Function<&MainActivity::getTimeFromProcessStart> {}, "getTimeFromProcessStart"},
{Function<&MainActivity::getLowMemoryThreshold> {}, "getLowMemoryThreshold"},
{Function<&MainActivity::hasHardwareKeyboard> {}, "hasHardwareKeyboard"},
{Function<&MainActivity::isTTSEnabled> {}, "isTTSEnabled"},
{Function<&MainActivity::isTTSInstalled> {}, "isTTSInstalled"},
{Function<&MainActivity::getAPIVersion> {}, "getAPIVersion"},
{Function<&MainActivity::getUserInputStatus> {}, "getUserInputStatus"},
{Function<&MainActivity::setIsPowerVR> {}, "setIsPowerVR"},
{Function<&MainActivity::setKeepScreenOnFlag> {}, "setKeepScreenOnFlag"},
{Function<&MainActivity::setVolume> {}, "setVolume"},
{Function<&MainActivity::vibrate> {}, "vibrate"},
{Function<&MainActivity::displayDialog> {}, "displayDialog"},
{Function<&MainActivity::getTextBoxBackend> {}, "getTextBoxBackend"},
{Function<&MainActivity::setTextBoxBackend> {}, "setTextBoxBackend"},
{Function<&MainActivity::getKeyFromKeyCode> {}, "getKeyFromKeyCode"},
{Function<&MainActivity::calculateAvailableDiskFreeSpace> {}, "calculateAvailableDiskFreeSpace"},
{Function<&MainActivity::tick> {}, "tick"},
{Function<&MainActivity::checkLicense> {}, "checkLicense"},
{Function<&MainActivity::getSystemService> {}, "getSystemService"},
{Function<&MainActivity::getPlatformStringVar> {}, "getPlatformStringVar"},
{Function<&MainActivity::getWindow> {}, "getWindow"},
{Function<&MainActivity::deviceIdCorrelationStart> {}, "deviceIdCorrelationStart"},
{Function<&MainActivity::initiateUserInput> {}, "initiateUserInput"},
{Function<&MainActivity::getUserInputString> {}, "getUserInputString"},
{Function<&MainActivity::quit> {}, "quit"},
{Function<&MainActivity::getWindowManager> {}, "getWindowManager"},
// Preemptive no-op stubs (prevents bad_function_call from empty JNI lookups)
{Function<&MainActivity::acquireMulticast> {}, "acquireMulticast"},
{Function<&MainActivity::releaseMulticast> {}, "releaseMulticast"},
{Function<&MainActivity::initializeMulticast> {}, "initializeMulticast"},
{Function<&MainActivity::isMulticastHeld> {}, "isMulticastHeld"},
{Function<&MainActivity::setMulticastReferenceCounting> {}, "setMulticastReferenceCounting"},
{Function<&MainActivity::buyGame> {}, "buyGame"},
{Function<&MainActivity::copyToPickedFile> {}, "copyToPickedFile"},
{Function<&MainActivity::getAccessToken> {}, "getAccessToken"},
// getBatteryMonitor returning null shared_ptr crashes the game when it
// dereferences; better to leave it NOT FOUND (game handles that gracefully).
// {Function<&MainActivity::getBatteryMonitor> {}, "getBatteryMonitor"},
{Function<&MainActivity::getCaretPosition> {}, "getCaretPosition"},
{Function<&MainActivity::setCaretPosition> {}, "setCaretPosition"},
{Function<&MainActivity::getClientId> {}, "getClientId"},
{Function<&MainActivity::getDebugMemoryInfo> {}, "getDebugMemoryInfo"},
{Function<&MainActivity::getImageData> {}, "getImageData"},
{Function<&MainActivity::getIsRunningInBrowserStack> {}, "getIsRunningInBrowserStack"},
{Function<&MainActivity::getKeyboardHeight> {}, "getKeyboardHeight"},
{Function<&MainActivity::getLegacyExternalStoragePath> {}, "getLegacyExternalStoragePath"},
{Function<&MainActivity::getProfileId> {}, "getProfileId"},
{Function<&MainActivity::getProfileName> {}, "getProfileName"},
{Function<&MainActivity::getSecureStorageKey> {}, "getSecureStorageKey"},
{Function<&MainActivity::setSecureStorageKey> {}, "setSecureStorageKey"},
// {Function<&MainActivity::getThermalMonitor> {}, "getThermalMonitor"},
{Function<&MainActivity::getUsableSpace> {}, "getUsableSpace"},
{Function<&MainActivity::hasBuyButtonWhenInvalidLicense> {}, "hasBuyButtonWhenInvalidLicense"},
// {Function<&MainActivity::initializeAppExitInfoHelper> {}, "initializeAppExitInfoHelper"},
// {Function<&MainActivity::initializeCrashManager> {}, "initializeCrashManager"},
{Function<&MainActivity::isTextToSpeechInProgress> {}, "isTextToSpeechInProgress"},
{Function<&MainActivity::launchUri> {}, "launchUri"},
{Function<&MainActivity::lockCursor> {}, "lockCursor"},
{Function<&MainActivity::unlockCursor> {}, "unlockCursor"},
{Function<&MainActivity::openAndroidAppSettings> {}, "openAndroidAppSettings"},
{Function<&MainActivity::openFile> {}, "openFile"},
{Function<&MainActivity::postScreenshotToFacebook> {}, "postScreenshotToFacebook"},
{Function<&MainActivity::requestStoragePermission> {}, "requestStoragePermission"},
{Function<&MainActivity::saveFile> {}, "saveFile"},
{Function<&MainActivity::setClipboard> {}, "setClipboard"},
{Function<&MainActivity::setFileDialogCallback> {}, "setFileDialogCallback"},
{Function<&MainActivity::setTTSLanguage> {}, "setTTSLanguage"},
{Function<&MainActivity::startTextToSpeech> {}, "startTextToSpeech"},
{Function<&MainActivity::stopTextToSpeech> {}, "stopTextToSpeech"},
{Function<&MainActivity::supportsTTSLanguage> {}, "supportsTTSLanguage"},
{Function<&MainActivity::share> {}, "share"},
{Function<&MainActivity::shareFile> {}, "shareFile"},
{Function<&MainActivity::supportsSizeQuery> {}, "supportsSizeQuery"},
{Function<&MainActivity::updateLocalization> {}, "updateLocalization"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(NotificationListenerService)
{Function<&NotificationListenerService::getDeviceRegistrationToken> {}, "getDeviceRegistrationToken"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(BatteryMonitor)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(ThermalMonitor)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(AppExitInfoHelper)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(CrashManager)
{Function<&CrashManager::getCrashUploadURI> {}, "getCrashUploadURI"},
{Function<&CrashManager::getExceptionUploadURI> {}, "getExceptionUploadURI"},
{Function<&CrashManager::uploadCrashFile> {}, "uploadCrashFile"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(JellyBeanDeviceManager)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(StoreListener)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(NativeStoreListener)
{Constructor<NativeStoreListener, JLong> {}},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(Store)
{Function<&Store::receivedLicenseResponse> {}, "receivedLicenseResponse"},
{Function<&Store::hasVerifiedLicense> {}, "hasVerifiedLicense"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(StoreFactory)
{Function<&StoreFactory::createGooglePlayStore> {}, "createGooglePlayStore"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(XboxInterop)
{Function<&XboxInterop::getLocalStoragePath> {}, "GetLocalStoragePath"},
{Function<&XboxInterop::readConfigFile> {}, "ReadConfigFile"},
{Function<&XboxInterop::getLocale> {}, "getLocale"},
{Function<&XboxInterop::invokeMSA> {}, "InvokeMSA"},
{Function<&XboxInterop::invokeAuthFlow> {}, "InvokeAuthFlow"},
{Function<&XboxInterop::initCLL> {}, "InitCLL"},
{Function<&XboxInterop::logCLL> {}, "LogCLL"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(XboxLoginCallback)
{Function<&XboxLoginCallback::onLogin> {}, "onLogin"},
{Function<&XboxLoginCallback::onSuccess> {}, "onSuccess"},
{Function<&XboxLoginCallback::onError> {}, "onError"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(InputStream)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(ByteArrayInputStream)
{Constructor<ByteArrayInputStream, std::shared_ptr<FakeJni::JByteArray>> {}},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(Certificate)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(X509Certificate)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(CertificateFactory)
{Function<&CertificateFactory::getInstance> {}, "getInstance"},
{Function<&CertificateFactory::generateCertificate> {}, "generateCertificate"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(TrustManager)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(X509TrustManager)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(TrustManagerFactory)
{Function<&TrustManagerFactory::getInstance> {}, "getInstance"},
{Function<&TrustManagerFactory::getTrustManagers> {}, "getTrustManagers"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(StrictHostnameVerifier)
{Constructor<StrictHostnameVerifier> {}},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(PackageSource)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(PackageSourceListener)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(NativePackageSourceListener)
{Constructor<NativePackageSourceListener> {}},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(PackageSourceFactory)
{Function<&PackageSourceFactory::createGooglePlayPackageSource> {}, "createGooglePlayPackageSource"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(Header)
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(HTTPResponse)
{Function<&HTTPResponse::getStatus> {}, "getStatus"},
{Function<&HTTPResponse::getBody> {}, "getBody"},
{Function<&HTTPResponse::getResponseCode> {}, "getResponseCode"},
{Function<&HTTPResponse::getHeaders> {}, "getHeaders"},
END_NATIVE_DESCRIPTOR

BEGIN_NATIVE_DESCRIPTOR(HTTPRequest)
{Function<&HTTPRequest::setURL> {}, "setURL"},
{Function<&HTTPRequest::setRequestBody> {}, "setRequestBody"},
{Function<&HTTPRequest::setCookieData> {}, "setCookieData"},
{Function<&HTTPRequest::setContentType> {}, "setContentType"},
{Function<&HTTPRequest::send> {}, "send"},
{Function<&HTTPRequest::abort> {}, "abort"},
{Constructor<HTTPRequest> {}},
END_NATIVE_DESCRIPTOR